#include <gtest/gtest.h>

#include <ZnMesh/MeshAttributeSet.h>
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshDescriptorCodec.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnMeshCook/SkinnedMesh.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <vector>

using namespace zen;

//------------------------------------------------------------------
// MeshDescriptor 保存 codec(ZMDS)・任意属性セット・モーフターゲット
//------------------------------------------------------------------
namespace
{
	/**
	* 全機能を使う descriptor を組む: 2 group / 四角形+三角形 / 法線・UV0・UV3・カラー1 / sourceIndex /
	* skin 2 joint+ウェイト / モーフ 2 本 / 任意属性(point float, faceVertex Float4, polygon UInt32, group Int32)。
	*/
	MeshDescriptor BuildRichFixture()
	{
		MeshDescriptor mesh{};
		const MeshPolygonGroupId groupA{ mesh.AddPolygonGroup(u8"M_Body", 0) };
		const MeshPolygonGroupId groupB{ mesh.AddPolygonGroup(u8"M_Trim", 3) };

		const Vector3f positions[5]{
			Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 1.0f, 0.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 0.0f },
			Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 0.5f, 2.0f, 0.5f } };
		std::vector<MeshPointId> points{};
		for (uint32_t i = 0; i < 5; ++i)
		{
			points.push_back(mesh.AddPoint(positions[i]));
			mesh.SetPointSourceIndex(points.back(), 100 + i);
		}
		const MeshPolygonId quad{ mesh.AddPolygon({ points[0], points[1], points[2], points[3] }, groupA, 1, MeshSmoothingMode::GroupMask) };
		const MeshPolygonId tri{ mesh.AddPolygon({ points[3], points[2], points[4] }, groupB, 0, MeshSmoothingMode::Hard) };
		(void)quad; (void)tri;

		for (uint32_t i = 0; i < mesh.GetFaceVertexCount(); ++i)
		{
			const MeshFaceVertexId fv{ i };
			mesh.SetFaceVertexNormal(fv, Vector3f{ 0.0f, 0.0f, 1.0f });
			mesh.SetFaceVertexTexCoord(fv, 0, MeshTexCoord2f{ 0.1f * i, 0.2f * i });
			if (i % 2 == 0)
				mesh.SetFaceVertexTexCoord(fv, 3, MeshTexCoord2f{ 1.0f, static_cast<float>(i) }); // 疎な UV3
			mesh.SetFaceVertexColor(fv, 1, LinearColor{ 0.5f, 0.25f, 0.125f, 1.0f });
		}

		// スキン
		const float identity[12]{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
		const float shifted[12]{ 1, 0, 0, -2.0f, 0, 1, 0, 0, 0, 0, 1, 0 };
		const MeshSkinJointId joint0{ mesh.AddSkinJoint(0xAB, Span<const float>{ identity, 12 }) };
		const MeshSkinJointId joint1{ mesh.AddSkinJoint(0xCD, Span<const float>{ shifted, 12 }) };
		for (uint32_t i = 0; i < 5; ++i)
		{
			MeshPointSkinWeights w{};
			(void)w.Add(joint0, 0.75f);
			(void)w.Add(joint1, 0.25f);
			mesh.SetPointSkinWeights(points[i], w);
		}

		// モーフ(1 本目は point 4 のみ・2 本目は全 point+法線デルタ)
		const MeshMorphTargetId smile{ mesh.AddMorphTarget(u8"smile") };
		mesh.SetMorphPointDelta(smile, points[4], Vector3f{ 0.0f, 0.5f, 0.0f });
		const MeshMorphTargetId blink{ mesh.AddMorphTarget(u8"blink") };
		for (uint32_t i = 0; i < 5; ++i)
			mesh.SetMorphPointDelta(blink, points[i], Vector3f{ 0.0f, 0.0f, 0.01f * i });
		mesh.SetMorphFaceVertexNormalDelta(blink, MeshFaceVertexId{ 2 }, Vector3f{ 0.1f, 0.0f, 0.0f });

		// 任意属性
		const MeshAttributeHandle paint{ mesh.AddCustomAttribute(MeshElementKind::Point, u8"paint_mask", MeshAttributeType::Float) };
		mesh.SetCustomAttribute<float>(paint, 1, 0.5f);
		mesh.SetCustomAttribute<float>(paint, 4, 1.0f);
		const MeshAttributeHandle tint{ mesh.AddCustomAttribute(MeshElementKind::FaceVertex, u8"tint", MeshAttributeType::Float4) };
		mesh.SetCustomAttribute<LinearColor>(tint, 6, LinearColor{ 1.0f, 0.0f, 0.0f, 1.0f });
		const MeshAttributeHandle lodHint{ mesh.AddCustomAttribute(MeshElementKind::Polygon, u8"lod_hint", MeshAttributeType::UInt32) };
		mesh.SetCustomAttribute<uint32_t>(lodHint, 1, 7u);
		const MeshAttributeHandle userId{ mesh.AddCustomAttribute(MeshElementKind::PolygonGroup, u8"user_id", MeshAttributeType::Int32) };
		mesh.SetCustomAttribute<int32_t>(userId, 0, -42);
		// 宣言だけで値を書かないチャンネル(未実体化のまま保存/復元されること)
		(void)mesh.AddCustomAttribute(MeshElementKind::Point, u8"unused", MeshAttributeType::Float3);
		return mesh;
	}

	template<typename T>
	void ExpectChannelEqual(const MeshAttributeChannel<T>& a, const MeshAttributeChannel<T>& b)
	{
		EXPECT_EQ(a.Size(), b.Size());
		ASSERT_EQ(a.WrittenMask().size(), b.WrittenMask().size());
		for (size_t i = 0; i < a.WrittenMask().size(); ++i)
		{
			EXPECT_EQ(a.WrittenMask()[i], b.WrittenMask()[i]);
			if (a.WrittenMask()[i] != 0)
				EXPECT_EQ(std::memcmp(&a.Values()[i], &b.Values()[i], sizeof(T)), 0);
		}
	}
}

TEST(MeshDescriptorCodecTest, RoundtripPreservesEverything)
{
	const MeshDescriptor source{ BuildRichFixture() };
	std::vector<MeshValidationIssue> issues{};
	ASSERT_TRUE(source.Validate(&issues));

	const std::vector<std::byte> blob{ BuildMeshDescriptorBlob(source) };
	ASSERT_FALSE(blob.empty());
	EXPECT_EQ(std::memcmp(blob.data(), "ZMDS", 4), 0);

	MeshDescriptor back{};
	ASSERT_TRUE(ParseMeshDescriptorBlob(Span<const std::byte>{ blob.data(), blob.size() }, back));
	ASSERT_TRUE(back.Validate(&issues));

	// 要素
	ASSERT_EQ(back.GetPointCount(), source.GetPointCount());
	ASSERT_EQ(back.GetFaceVertexCount(), source.GetFaceVertexCount());
	ASSERT_EQ(back.GetPolygonCount(), source.GetPolygonCount());
	ASSERT_EQ(back.GetPolygonGroupCount(), source.GetPolygonGroupCount());
	for (uint32_t i = 0; i < source.GetPointCount(); ++i)
	{
		EXPECT_EQ(back.GetPointPosition(MeshPointId{ i }), source.GetPointPosition(MeshPointId{ i }));
		EXPECT_EQ(back.GetPointSourceIndex(MeshPointId{ i }), 100u + i);
	}
	for (uint32_t i = 0; i < source.GetPolygonCount(); ++i)
	{
		const MeshPolygon& a{ source.GetPolygon(MeshPolygonId{ i }) };
		const MeshPolygon& b{ back.GetPolygon(MeshPolygonId{ i }) };
		EXPECT_EQ(a.firstFaceVertex, b.firstFaceVertex);
		EXPECT_EQ(a.faceVertexCount, b.faceVertexCount);
		EXPECT_EQ(a.polygonGroup, b.polygonGroup);
		EXPECT_EQ(a.smoothingGroup, b.smoothingGroup);
		EXPECT_EQ(a.smoothingMode, b.smoothingMode);
	}
	EXPECT_TRUE(back.GetPolygonGroup(MeshPolygonGroupId{ 0 }).name == u8"M_Body");
	EXPECT_EQ(back.GetPolygonGroup(MeshPolygonGroupId{ 1 }).importedMaterialIndex, 3u);

	// 固定属性(疎な UV3 と未使用チャンネルの「未実体化」も含めて一致)
	ExpectChannelEqual(source.FaceVertexAttributes().normals, back.FaceVertexAttributes().normals);
	ExpectChannelEqual(source.FaceVertexAttributes().tangents, back.FaceVertexAttributes().tangents);
	for (size_t c = 0; c < kMaxMeshTexCoordChannels; ++c)
		ExpectChannelEqual(source.FaceVertexAttributes().texCoords[c], back.FaceVertexAttributes().texCoords[c]);
	for (size_t c = 0; c < kMaxMeshColorChannels; ++c)
		ExpectChannelEqual(source.FaceVertexAttributes().colors[c], back.FaceVertexAttributes().colors[c]);
	EXPECT_FALSE(back.FaceVertexAttributes().tangents.HasAnyValues());
	EXPECT_TRUE(back.HasFaceVertexTexCoord(MeshFaceVertexId{ 2 }, 3));
	EXPECT_FALSE(back.HasFaceVertexTexCoord(MeshFaceVertexId{ 3 }, 3));

	// スキン
	ASSERT_EQ(back.GetSkinJointCount(), 2u);
	EXPECT_EQ(back.GetSkinJoint(MeshSkinJointId{ 1 }).pathHash, 0xCDu);
	EXPECT_FLOAT_EQ(back.GetSkinJoint(MeshSkinJointId{ 1 }).inverseBind[3], -2.0f);
	ExpectChannelEqual(source.PointAttributes().skinWeights, back.PointAttributes().skinWeights);

	// モーフ
	ASSERT_EQ(back.GetMorphTargetCount(), 2u);
	const MeshMorphTargetId smile{ back.FindMorphTarget(u8"smile") };
	ASSERT_TRUE(smile.IsValid());
	EXPECT_FALSE(back.HasMorphPointDelta(smile, MeshPointId{ 0 }));
	EXPECT_EQ(back.GetMorphPointDelta(smile, MeshPointId{ 0 }), Vector3f(0.0f, 0.0f, 0.0f));
	EXPECT_EQ(back.GetMorphPointDelta(smile, MeshPointId{ 4 }), Vector3f(0.0f, 0.5f, 0.0f));
	const MeshMorphTargetId blink{ back.FindMorphTarget(u8"blink") };
	ASSERT_TRUE(blink.IsValid());
	EXPECT_EQ(back.GetMorphFaceVertexNormalDelta(blink, MeshFaceVertexId{ 2 }), Vector3f(0.1f, 0.0f, 0.0f));
	EXPECT_FALSE(back.HasMorphFaceVertexNormalDelta(blink, MeshFaceVertexId{ 3 }));

	// 任意属性
	const MeshAttributeHandle paint{ back.FindCustomAttribute(MeshElementKind::Point, u8"paint_mask") };
	ASSERT_TRUE(paint.IsValid());
	EXPECT_FALSE(back.HasCustomAttribute(paint, 0));
	EXPECT_FLOAT_EQ(back.GetCustomAttribute<float>(paint, 1), 0.5f);
	EXPECT_FLOAT_EQ(back.GetCustomAttributeOr<float>(paint, 0, -1.0f), -1.0f);
	const MeshAttributeHandle tint{ back.FindCustomAttribute(MeshElementKind::FaceVertex, u8"tint") };
	ASSERT_TRUE(tint.IsValid());
	EXPECT_EQ(back.GetCustomAttribute<LinearColor>(tint, 6).GetR(), 1.0f);
	const MeshAttributeHandle lodHint{ back.FindCustomAttribute(MeshElementKind::Polygon, u8"lod_hint") };
	EXPECT_EQ(back.GetCustomAttribute<uint32_t>(lodHint, 1), 7u);
	const MeshAttributeHandle userId{ back.FindCustomAttribute(MeshElementKind::PolygonGroup, u8"user_id") };
	EXPECT_EQ(back.GetCustomAttribute<int32_t>(userId, 0), -42);
	const MeshAttributeHandle unused{ back.FindCustomAttribute(MeshElementKind::Point, u8"unused") };
	ASSERT_TRUE(unused.IsValid());
	EXPECT_EQ(back.CustomAttributes(MeshElementKind::Point).GetChannel(unused.index).type, MeshAttributeType::Float3);
	EXPECT_FALSE(back.CustomAttributes(MeshElementKind::Point).GetChannel(unused.index).HasStorage());

	// 復元後も派生データ(エッジ)と cook が動く。
	EXPECT_EQ(back.GetEdgeCount(), source.GetEdgeCount());
	const SkinnedRenderMeshData cooked{ BuildSkinnedRenderMesh(back) };
	EXPECT_EQ(cooked.skinJointPathHashes.size(), 2u);
	EXPECT_FALSE(cooked.base.indices.empty());

	// 再保存はバイト一致(決定性)。
	const std::vector<std::byte> blob2{ BuildMeshDescriptorBlob(back) };
	EXPECT_EQ(blob, blob2);
}

TEST(MeshDescriptorCodecTest, RejectsCorruptBlobs)
{
	const MeshDescriptor source{ BuildRichFixture() };
	const std::vector<std::byte> blob{ BuildMeshDescriptorBlob(source) };
	MeshDescriptor out{};

	// 空 / 切り詰め / 末尾ゴミ / magic 破壊 / version 破壊 / faceVertex → point 範囲外
	EXPECT_FALSE(ParseMeshDescriptorBlob(Span<const std::byte>{}, out));
	EXPECT_FALSE(ParseMeshDescriptorBlob(Span<const std::byte>{ blob.data(), blob.size() - 1 }, out));
	{
		std::vector<std::byte> longer{ blob };
		longer.push_back(std::byte{ 0 });
		EXPECT_FALSE(ParseMeshDescriptorBlob(Span<const std::byte>{ longer.data(), longer.size() }, out));
	}
	{
		std::vector<std::byte> bad{ blob };
		bad[0] = std::byte{ 'X' };
		EXPECT_FALSE(ParseMeshDescriptorBlob(Span<const std::byte>{ bad.data(), bad.size() }, out));
	}
	{
		std::vector<std::byte> bad{ blob };
		bad[4] = std::byte{ 0xFF };
		EXPECT_FALSE(ParseMeshDescriptorBlob(Span<const std::byte>{ bad.data(), bad.size() }, out));
	}
	{
		// header(8) + counts(6 + 4 + 3)*4 = 60 → positions 5×12 = 60 → faceVertexPoints は offset 120。
		std::vector<std::byte> bad{ blob };
		const uint32_t outOfRange{ 999u };
		std::memcpy(bad.data() + 120, &outOfRange, sizeof(outOfRange));
		EXPECT_FALSE(ParseMeshDescriptorBlob(Span<const std::byte>{ bad.data(), bad.size() }, out));
	}
	// 失敗時は out が空に戻っている。
	EXPECT_EQ(out.GetPointCount(), 0u);
	EXPECT_EQ(out.GetMorphTargetCount(), 0u);
}

TEST(MeshDescriptorCodecTest, EmptyDescriptorRoundtrips)
{
	MeshDescriptor empty{};
	const std::vector<std::byte> blob{ BuildMeshDescriptorBlob(empty) };
	MeshDescriptor back{};
	ASSERT_TRUE(ParseMeshDescriptorBlob(Span<const std::byte>{ blob.data(), blob.size() }, back));
	EXPECT_EQ(back.GetPointCount(), 0u);
	EXPECT_TRUE(back.Validate());
}

TEST(MeshAttributeSetTest, AddFindAndTypeMismatch)
{
	MeshDescriptor mesh{};
	const MeshPointId p0{ mesh.AddPoint(Vector3f{ 0, 0, 0 }) };
	const MeshAttributeHandle a{ mesh.AddCustomAttribute(MeshElementKind::Point, u8"mask", MeshAttributeType::Float) };
	ASSERT_TRUE(a.IsValid());
	// 同名・同型 = 同じハンドル、同名・別型 = 無効。
	EXPECT_EQ(mesh.AddCustomAttribute(MeshElementKind::Point, u8"mask", MeshAttributeType::Float), a);
	EXPECT_FALSE(mesh.AddCustomAttribute(MeshElementKind::Point, u8"mask", MeshAttributeType::Float3).IsValid());
	EXPECT_FALSE(mesh.FindCustomAttribute(MeshElementKind::Point, u8"nope").IsValid());
	// 別 kind の同名は独立。
	const MeshAttributeHandle b{ mesh.AddCustomAttribute(MeshElementKind::Polygon, u8"mask", MeshAttributeType::UInt32) };
	ASSERT_TRUE(b.IsValid());
	EXPECT_NE(a, b);

	// 要素追加に追随して論理サイズが伸びる(属性を先に宣言してから point を足す)。
	mesh.SetCustomAttribute<float>(a, p0.GetValue(), 0.25f);
	const MeshPointId p1{ mesh.AddPoint(Vector3f{ 1, 0, 0 }) };
	const MeshPointId p2{ mesh.AddPoint(Vector3f{ 0, 1, 0 }) };
	EXPECT_EQ(mesh.CustomAttributes(MeshElementKind::Point).ElementCount(), 3u);
	EXPECT_TRUE(mesh.HasCustomAttribute(a, 0));
	EXPECT_FALSE(mesh.HasCustomAttribute(a, 2));
	(void)mesh.AddPolygon({ p0, p1, p2 });
	EXPECT_EQ(mesh.CustomAttributes(MeshElementKind::Polygon).ElementCount(), 1u);
	EXPECT_EQ(mesh.CustomAttributes(MeshElementKind::FaceVertex).ElementCount(), 3u);
	mesh.SetCustomAttribute<uint32_t>(b, 0, 9u);
	EXPECT_EQ(mesh.GetCustomAttribute<uint32_t>(b, 0), 9u);
	EXPECT_TRUE(mesh.Validate());

	// モーフも要素追加に追随する。
	const MeshMorphTargetId m{ mesh.AddMorphTarget(u8"m") };
	const MeshPointId p3{ mesh.AddPoint(Vector3f{ 1, 1, 0 }) };
	(void)mesh.AddPolygon({ p1, p3, p2 });
	EXPECT_EQ(mesh.GetMorphTarget(m).pointDeltas.Size(), 4u);
	EXPECT_EQ(mesh.GetMorphTarget(m).faceVertexNormalDeltas.Size(), 6u);
	mesh.SetMorphPointDelta(m, p3, Vector3f{ 0, 0, 1 });
	EXPECT_TRUE(mesh.Validate());

	// Clear で全部消える。
	mesh.Clear();
	EXPECT_EQ(mesh.CustomAttributes(MeshElementKind::Point).ChannelCount(), 0u);
	EXPECT_EQ(mesh.GetMorphTargetCount(), 0u);
}
