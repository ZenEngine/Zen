#include <cstdint>
#include <ZnMeshCook/RenderMesh.h>
#include <gtest/gtest.h>

#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnCore/Misc/Guid.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <vector>
#include <ZenTesting/TempDirectory.h>

using namespace zen;

namespace
{
	/** 小さな起伏付きグリッドの SkinnedRenderMeshData(ウェイトは頂点 index パターン)。 */
	SkinnedRenderMeshData MakeSkinnedGrid(const uint32_t cells)
	{
		SkinnedRenderMeshData mesh{};
		RenderMeshData& base{ mesh.base };
		for (uint32_t z = 0; z <= cells; ++z)
		{
			for (uint32_t x = 0; x <= cells; ++x)
			{
				StaticMeshVertex v{};
				v.position[0] = static_cast<float>(x);
				v.position[1] = 0.25f * static_cast<float>((x + z) % 3);
				v.position[2] = static_cast<float>(z);
				v.normal[1] = 1.0f;
				v.uv[0] = static_cast<float>(x) / static_cast<float>(cells);
				v.uv[1] = static_cast<float>(z) / static_cast<float>(cells);
				base.vertices.push_back(v);

				const uint32_t i{ static_cast<uint32_t>(base.vertices.size() - 1) };
				SkinWeight w{};
				w.joints[0] = static_cast<uint16_t>(i % 3);
				w.joints[1] = static_cast<uint16_t>((i + 1) % 3);
				w.weights[0] = 40000;
				w.weights[1] = 25535; // Σ = 65535
				mesh.weights.push_back(w);
			}
		}
		const auto vertexAt{ [&](uint32_t x, uint32_t z) { return z * (cells + 1) + x; } };
		for (uint32_t z = 0; z < cells; ++z)
		{
			for (uint32_t x = 0; x < cells; ++x)
			{
				const uint32_t i00{ vertexAt(x, z) }, i10{ vertexAt(x + 1, z) };
				const uint32_t i01{ vertexAt(x, z + 1) }, i11{ vertexAt(x + 1, z + 1) };
				base.indices.insert(base.indices.end(), { i00, i01, i10, i10, i01, i11 });
			}
		}
		base.subMeshes.push_back(StaticMeshSubMesh{
			.firstIndex = 0, .indexCount = static_cast<uint32_t>(base.indices.size()), .materialSlot = 0 });
		base.boundsMin = Vector3f{ 0.0f, 0.0f, 0.0f };
		base.boundsMax = Vector3f{ static_cast<float>(cells), 0.5f, static_cast<float>(cells) };

		mesh.skeletonGuid = Guid::Generate();
		mesh.skinJointPathHashes = { HashJointPath(u8"root"), HashJointPath(u8"root/a"), HashJointPath(u8"root/a/b") };
		mesh.inverseBind.resize(mesh.skinJointPathHashes.size() * 12, 0.0f);
		for (size_t j = 0; j < mesh.skinJointPathHashes.size(); ++j)
		{
			// 適当な非自明値(row-major 3x4 の対角+平行移動)。
			mesh.inverseBind[j * 12 + 0] = 1.0f;
			mesh.inverseBind[j * 12 + 5] = 1.0f;
			mesh.inverseBind[j * 12 + 10] = 1.0f;
			mesh.inverseBind[j * 12 + 3] = static_cast<float>(j) * 0.5f;
		}
		mesh.jointBounds = { 1.5f, 2.0f, 0.75f };
		mesh.quantBoundsMin = Vector3f{ -1.0f, -2.0f, -1.0f };
		mesh.quantBoundsMax = Vector3f{ static_cast<float>(cells) + 1.0f, 3.0f, static_cast<float>(cells) + 1.0f };
		return mesh;
	}
}

//------------------------------------------------------------------
// Skeleton roundtrip
//------------------------------------------------------------------
TEST(SkinnedMeshCookTest, SkeletonRoundtripPreservesJointsAndNames)
{
	SkeletonData skeleton{};
	{
		SkeletonJointData root{};
		root.pathHash = HashJointPath(u8"root");
		root.parentIndex = -1;
		root.bindTranslation = Vector3f{ 0.0f, 1.0f, 0.0f };
		root.name = String{ u8"root" };
		skeleton.joints.push_back(root);

		SkeletonJointData spine{};
		spine.pathHash = HashJointPath(u8"root/spine");
		spine.parentIndex = 0;
		spine.bindTranslation = Vector3f{ 0.0f, 0.5f, 0.0f };
		spine.bindRotation = Quaternion{ 0.0f, 0.7071068f, 0.0f, 0.7071068f };
		spine.name = String{ u8"spine" };
		skeleton.joints.push_back(spine);

		SkeletonJointData hand{};
		hand.pathHash = HashJointPath(u8"root/spine/hand_l");
		hand.parentIndex = 1;
		hand.bindTranslation = Vector3f{ 0.3f, 0.0f, 0.0f };
		hand.bindScale = Vector3f{ 2.0f, 2.0f, 2.0f };
		hand.name = String{ u8"hand_l" };
		skeleton.joints.push_back(hand);
	}

	const zen::test::TempDirectory scratch{ "ZenSkinnedCookTest_skeleton" };
	const std::filesystem::path file{
		scratch / "ZenSkinnedCookTest_skeleton.znasset" };
	ASSERT_TRUE(WriteSkeletonAssetFile(file.u8string().c_str(), Guid::Generate(), skeleton));

	SkeletonData loaded{};
	ASSERT_TRUE(ReadSkeletonAssetFile(file.u8string().c_str(), loaded));
	std::filesystem::remove(file);

	ASSERT_EQ(loaded.joints.size(), skeleton.joints.size());
	for (size_t i = 0; i < skeleton.joints.size(); ++i)
	{
		const SkeletonJointData& expected{ skeleton.joints[i] };
		const SkeletonJointData& actual{ loaded.joints[i] };
		EXPECT_EQ(actual.pathHash, expected.pathHash);
		EXPECT_EQ(actual.parentIndex, expected.parentIndex);
		EXPECT_LT(actual.parentIndex, static_cast<int32_t>(i)); // 親→子順の不変量
		EXPECT_EQ(actual.bindTranslation, expected.bindTranslation);
		EXPECT_EQ(actual.bindRotation, expected.bindRotation);
		EXPECT_EQ(actual.bindScale, expected.bindScale);
		EXPECT_EQ(actual.name, expected.name);
	}
}

//------------------------------------------------------------------
// SkinnedMesh roundtrip(メッシュレット込み)
//------------------------------------------------------------------
TEST(SkinnedMeshCookTest, SkinnedMeshRoundtripPreservesGeometryAndBinding)
{
	SkinnedRenderMeshData mesh{ MakeSkinnedGrid(12) };
	BuildMeshlets(mesh.base); // ウェイトは vertices 並列 = meshlet 化で再配置されないことも検証対象
	ASSERT_FALSE(mesh.base.meshlets.empty());
	ASSERT_EQ(mesh.weights.size(), mesh.base.vertices.size());

	const zen::test::TempDirectory scratch{ "ZenSkinnedCookTest_mesh" };
	const std::filesystem::path file{
		scratch / "ZenSkinnedCookTest_mesh.znasset" };
	ASSERT_TRUE(WriteSkinnedMeshAssetFile(file.u8string().c_str(), Guid::Generate(), mesh));

	SkinnedRenderMeshData loaded{};
	ASSERT_TRUE(ReadSkinnedMeshAssetFile(file.u8string().c_str(), loaded));
	std::filesystem::remove(file);

	ASSERT_EQ(loaded.base.vertices.size(), mesh.base.vertices.size());
	EXPECT_EQ(0, std::memcmp(loaded.base.vertices.data(), mesh.base.vertices.data(),
		mesh.base.vertices.size() * sizeof(StaticMeshVertex)));
	EXPECT_EQ(loaded.base.indices, mesh.base.indices);
	ASSERT_EQ(loaded.base.meshlets.size(), mesh.base.meshlets.size());
	EXPECT_EQ(0, std::memcmp(loaded.base.meshlets.data(), mesh.base.meshlets.data(),
		mesh.base.meshlets.size() * sizeof(StaticMeshMeshlet)));
	EXPECT_EQ(loaded.base.meshletVertices, mesh.base.meshletVertices);
	EXPECT_EQ(loaded.base.meshletTriangles, mesh.base.meshletTriangles);

	ASSERT_EQ(loaded.weights.size(), mesh.weights.size());
	EXPECT_EQ(0, std::memcmp(loaded.weights.data(), mesh.weights.data(),
		mesh.weights.size() * sizeof(SkinWeight)));

	EXPECT_EQ(loaded.skeletonGuid, mesh.skeletonGuid);
	EXPECT_EQ(loaded.skinJointPathHashes, mesh.skinJointPathHashes);
	EXPECT_EQ(loaded.inverseBind, mesh.inverseBind);
	EXPECT_EQ(loaded.jointBounds, mesh.jointBounds);
	EXPECT_EQ(loaded.quantBoundsMin, mesh.quantBoundsMin);
	EXPECT_EQ(loaded.quantBoundsMax, mesh.quantBoundsMax);
}

//------------------------------------------------------------------
// 離散 LOD roundtrip(SkinnedMeshLod.md: LOD1.. テーブル+7 bulk/LOD+自動しきい値)
//------------------------------------------------------------------
TEST(SkinnedMeshCookTest, SkinnedMeshLodChainRoundtrips)
{
	SkinnedRenderMeshData lod0{ MakeSkinnedGrid(12) };
	std::vector<SkinnedRenderMeshData> lods{};
	lods.push_back(MakeSkinnedGrid(6));
	lods.push_back(MakeSkinnedGrid(3));
	BuildMeshlets(lod0.base);
	for (SkinnedRenderMeshData& lod : lods)
	{
		BuildMeshlets(lod.base);
	}

	const zen::test::TempDirectory scratch{ "ZenSkinnedCookTest_lods" };
	const std::filesystem::path file{
		scratch / "ZenSkinnedCookTest_lods.znasset" };
	ASSERT_TRUE(WriteSkinnedMeshAssetFile(file.u8string().c_str(), Guid::Generate(), lod0,
		Span<const SkinnedRenderMeshData>{ lods.data(), lods.size() }));

	LoadedSkinnedRenderMesh loaded{};
	ASSERT_TRUE(ReadSkinnedMeshAssetFile(file.u8string().c_str(), loaded));
	std::filesystem::remove(file);

	// root(LOD0)は従来どおり。
	ASSERT_EQ(loaded.view.base.vertices.size(), lod0.base.vertices.size());
	ASSERT_EQ(loaded.view.weights.size(), lod0.weights.size());

	// LOD1..: 区画・palette・しきい値(自動 0.5^i)が段ごとに復元される。
	ASSERT_EQ(loaded.lods.size(), lods.size());
	for (size_t i = 0; i < lods.size(); ++i)
	{
		const SkinnedRenderMeshData& expected{ lods[i] };
		const LoadedSkinnedMeshLod& actual{ loaded.lods[i] };
		ASSERT_EQ(actual.view.base.vertices.size(), expected.base.vertices.size());
		EXPECT_EQ(0, std::memcmp(actual.view.base.vertices.data(), expected.base.vertices.data(),
			expected.base.vertices.size() * sizeof(StaticMeshVertex)));
		ASSERT_EQ(actual.view.weights.size(), expected.weights.size());
		EXPECT_EQ(0, std::memcmp(actual.view.weights.data(), expected.weights.data(),
			expected.weights.size() * sizeof(SkinWeight)));
		ASSERT_EQ(actual.view.base.indices.size(), expected.base.indices.size());
		ASSERT_EQ(actual.view.base.subMeshes.size(), expected.base.subMeshes.size());
		ASSERT_EQ(actual.view.base.meshlets.size(), expected.base.meshlets.size());
		ASSERT_EQ(actual.view.base.meshletLods.size(), expected.base.meshletLods.size());
		ASSERT_EQ(actual.view.skinJointPathHashes.size(), expected.skinJointPathHashes.size());
		EXPECT_TRUE(std::equal(actual.view.skinJointPathHashes.begin(),
			actual.view.skinJointPathHashes.end(), expected.skinJointPathHashes.begin()));
		ASSERT_EQ(actual.view.inverseBind.size(), expected.inverseBind.size());
		EXPECT_TRUE(std::equal(actual.view.inverseBind.begin(), actual.view.inverseBind.end(),
			expected.inverseBind.begin()));
		ASSERT_EQ(actual.view.jointBounds.size(), expected.jointBounds.size());
		EXPECT_FLOAT_EQ(actual.screenSize, std::pow(0.5f, static_cast<float>(i + 1)));
		// 共通メタ(骨格/量子化 AABB/マテリアル)は root から引き継がれる。
		EXPECT_EQ(actual.view.skeletonGuid, loaded.view.skeletonGuid);
		EXPECT_EQ(actual.view.quantBoundsMin, loaded.view.quantBoundsMin);
		EXPECT_EQ(actual.view.quantBoundsMax, loaded.view.quantBoundsMax);
	}
}

//------------------------------------------------------------------
// 溶接: 属性同値・ウェイト相違の control point は結合されない
//------------------------------------------------------------------
namespace
{
	/**
	* 同一位置に 2 枚の三角形(別 point・同 normal/uv)を持つ MeshDescriptor を作る。
	* pointWeights の与え方で「ウェイト同値 → 溶接される」「相違 → されない」を切り替えて検証する。
	*/
	struct WeldFixture final
	{
		MeshDescriptor mesh{};
		std::vector<MeshPointId> pointsA{};
		std::vector<MeshPointId> pointsB{};

		/** joint を 1 本(単位 inverse bind)追加する補助。 */
		MeshSkinJointId AddIdentityJoint(uint64_t pathHash)
		{
			const float identity[12]{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
			return mesh.AddSkinJoint(pathHash, Span<const float>{ identity, 12 });
		}

		/** 全 point を joint 1 本へ全振り(単一影響)。 */
		void BindAll(MeshSkinJointId joint)
		{
			for (uint32_t p = 0; p < mesh.GetPointCount(); ++p)
			{
				MeshPointSkinWeights w{};
				(void)w.Add(joint, 1.0f);
				mesh.SetPointSkinWeights(MeshPointId{ p }, w);
			}
		}

		WeldFixture()
		{
			const Vector3f positions[3]{
				Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 0.0f, 1.0f } };
			for (const Vector3f& p : positions) { pointsA.push_back(mesh.AddPoint(p)); }
			for (const Vector3f& p : positions) { pointsB.push_back(mesh.AddPoint(p)); } // 同位置・別 point

			(void)mesh.AddPolygon({ pointsA[0], pointsA[1], pointsA[2] });
			(void)mesh.AddPolygon({ pointsB[0], pointsB[1], pointsB[2] });
			for (uint32_t i = 0; i < mesh.GetFaceVertexCount(); ++i)
			{
				mesh.SetFaceVertexNormal(MeshFaceVertexId{ i }, Vector3f{ 0.0f, 1.0f, 0.0f });
				mesh.SetFaceVertexTexCoord(MeshFaceVertexId{ i }, 0, MeshTexCoord2f{ 0.25f, 0.75f });
			}
		}
	};
}

TEST(SkinnedMeshCookTest, WeldingKeepsVerticesWithDifferentWeightsSeparate)
{
	WeldFixture fixture{};
	// point 0..2(三角形A)= joint0 全振り / point 3..5(三角形B)= joint1 全振り。
	const MeshSkinJointId joint0{ fixture.AddIdentityJoint(0x10) };
	const MeshSkinJointId joint1{ fixture.AddIdentityJoint(0x20) };
	for (uint32_t p = 0; p < 6; ++p)
	{
		MeshPointSkinWeights w{};
		(void)w.Add(p < 3 ? joint0 : joint1, 1.0f);
		fixture.mesh.SetPointSkinWeights(MeshPointId{ p }, w);
	}

	const SkinnedRenderMeshData result{ BuildSkinnedRenderMesh(fixture.mesh) };

	// 属性は完全同値だがウェイトが異なる → 溶接されず 6 頂点のまま。
	EXPECT_EQ(result.base.vertices.size(), 6u);
	ASSERT_EQ(result.weights.size(), result.base.vertices.size());
}

TEST(SkinnedMeshCookTest, WeldingMergesVerticesWithIdenticalWeights)
{
	WeldFixture fixture{};
	(void)fixture.AddIdentityJoint(0x10);
	(void)fixture.AddIdentityJoint(0x20);
	const MeshSkinJointId joint2{ fixture.AddIdentityJoint(0x30) };
	fixture.BindAll(joint2);

	const SkinnedRenderMeshData result{ BuildSkinnedRenderMesh(fixture.mesh) };

	// 属性もウェイトも同値 → 位置ごとに溶接され 3 頂点。
	EXPECT_EQ(result.base.vertices.size(), 3u);
	ASSERT_EQ(result.weights.size(), result.base.vertices.size());
	for (const SkinWeight& w : result.weights)
	{
		EXPECT_EQ(w.joints[0], 2);
		EXPECT_EQ(w.weights[0], 65535);
	}
}

//------------------------------------------------------------------
// ウェイト量子化・SkinBinding・jointBounds は cook が descriptor から導く
//------------------------------------------------------------------
TEST(SkinnedMeshCookTest, QuantizeSkinWeightSelectsTopFourAndNormalizes)
{
	// 6 影響(合計 1.0 でない・同一 joint 重複あり)→ 上位 4・Σ=65535・降順。
	MeshPointSkinWeights w{};
	(void)w.Add(MeshSkinJointId{ 0 }, 0.10f);
	(void)w.Add(MeshSkinJointId{ 1 }, 0.50f);
	(void)w.Add(MeshSkinJointId{ 2 }, 0.05f);
	(void)w.Add(MeshSkinJointId{ 3 }, 0.30f);
	(void)w.Add(MeshSkinJointId{ 4 }, 0.02f);
	(void)w.Add(MeshSkinJointId{ 0 }, 0.10f); // joint 0 合算 → 0.20
	const SkinWeight q{ QuantizeSkinWeight(w) };
	EXPECT_EQ(q.joints[0], 1);
	EXPECT_EQ(q.joints[1], 3);
	EXPECT_EQ(q.joints[2], 0);
	EXPECT_EQ(q.joints[3], 2);
	uint32_t sum{ 0 };
	for (int i = 0; i < 4; ++i) { sum += q.weights[i]; }
	EXPECT_EQ(sum, 65535u);
	EXPECT_GT(q.weights[0], q.weights[1]);
	EXPECT_GT(q.weights[1], q.weights[2]);
	EXPECT_GT(q.weights[2], q.weights[3]);

	// 影響 0 本 = joint 0 全振り。
	const SkinWeight none{ QuantizeSkinWeight(MeshPointSkinWeights{}) };
	EXPECT_EQ(none.joints[0], 0);
	EXPECT_EQ(none.weights[0], 65535);
}

TEST(SkinnedMeshCookTest, BuildCopiesSkinBindingAndComputesJointBounds)
{
	WeldFixture fixture{};
	// joint0: 単位。joint1: X へ -2 平行移動する inverse bind(= joint 原点が x=+2 にある)。
	const MeshSkinJointId joint0{ fixture.AddIdentityJoint(0xA1) };
	const float shifted[12]{ 1, 0, 0, -2.0f, 0, 1, 0, 0, 0, 0, 1, 0 };
	const MeshSkinJointId joint1{ fixture.mesh.AddSkinJoint(0xB2, Span<const float>{ shifted, 12 }) };
	// 三角形A(point 0..2)= joint0、三角形B(point 3..5)= joint1。
	for (uint32_t p = 0; p < 6; ++p)
	{
		MeshPointSkinWeights w{};
		(void)w.Add(p < 3 ? joint0 : joint1, 1.0f);
		fixture.mesh.SetPointSkinWeights(MeshPointId{ p }, w);
	}

	std::vector<MeshValidationIssue> issues{};
	ASSERT_TRUE(fixture.mesh.Validate(&issues));
	const SkinnedRenderMeshData result{ BuildSkinnedRenderMesh(fixture.mesh) };

	ASSERT_EQ(result.skinJointPathHashes.size(), 2u);
	EXPECT_EQ(result.skinJointPathHashes[0], 0xA1u);
	EXPECT_EQ(result.skinJointPathHashes[1], 0xB2u);
	ASSERT_EQ(result.inverseBind.size(), 24u);
	EXPECT_FLOAT_EQ(result.inverseBind[12 + 3], -2.0f);
	ASSERT_EQ(result.jointBounds.size(), 2u);
	// joint0: 原点から点 (1,0,0)/(0,0,1) まで = 1。joint1: 原点 x=2 から (0,0,1) まで = sqrt(5)。
	EXPECT_NEAR(result.jointBounds[0], 1.0f, 1e-5f);
	EXPECT_NEAR(result.jointBounds[1], std::sqrt(5.0f), 1e-5f);
}

TEST(SkinnedMeshCookTest, ValidateRejectsSkinWeightsWithoutJointsAndOutOfRangeJoints)
{
	{
		WeldFixture fixture{};
		MeshPointSkinWeights w{};
		(void)w.Add(MeshSkinJointId{ 0 }, 1.0f);
		fixture.mesh.SetPointSkinWeights(MeshPointId{ 0 }, w); // skin joint 無しでウェイトだけ
		std::vector<MeshValidationIssue> issues{};
		EXPECT_FALSE(fixture.mesh.Validate(&issues));
		EXPECT_TRUE(std::any_of(issues.begin(), issues.end(),
			[](const MeshValidationIssue& i) { return i.code == MeshValidationCode::InvalidSkinWeight; }));
	}
	{
		WeldFixture fixture{};
		const MeshSkinJointId joint0{ fixture.AddIdentityJoint(0x1) };
		fixture.BindAll(joint0);
		MeshPointSkinWeights bad{};
		(void)bad.Add(MeshSkinJointId{ 7 }, 1.0f); // 範囲外 joint
		fixture.mesh.SetPointSkinWeights(MeshPointId{ 2 }, bad);
		std::vector<MeshValidationIssue> issues{};
		EXPECT_FALSE(fixture.mesh.Validate(&issues));
	}
	{
		WeldFixture fixture{};
		const MeshSkinJointId joint0{ fixture.AddIdentityJoint(0x1) };
		MeshPointSkinWeights w{};
		(void)w.Add(joint0, 1.0f);
		fixture.mesh.SetPointSkinWeights(MeshPointId{ 0 }, w); // 残りは未設定 = 警告のみ
		std::vector<MeshValidationIssue> issues{};
		EXPECT_TRUE(fixture.mesh.Validate(&issues));
		EXPECT_EQ(std::count_if(issues.begin(), issues.end(),
			[](const MeshValidationIssue& i) { return i.code == MeshValidationCode::MissingSkinWeight; }), 5);
	}
}

//------------------------------------------------------------------
// AnimClip roundtrip
//------------------------------------------------------------------
TEST(SkinnedMeshCookTest, AnimClipRoundtripPreservesTracksAndRootMotion)
{
	AnimClipData clip{};
	clip.frameRate = 30.0f;
	clip.frameCount = 4;
	clip.duration = 3.0f / 30.0f;
	clip.jointPathHashes = { HashJointPath(u8"root"), HashJointPath(u8"root/spine") };
	const uint32_t samples{ clip.frameCount * static_cast<uint32_t>(clip.jointPathHashes.size()) };
	for (uint32_t s = 0; s < samples; ++s)
	{
		clip.rotations.insert(clip.rotations.end(),
			{ 0.0f, 0.0f, 0.0f, 1.0f - static_cast<float>(s) * 0.001f });
		clip.translations.insert(clip.translations.end(),
			{ static_cast<float>(s), static_cast<float>(s) * 0.5f, -static_cast<float>(s) });
		clip.scales.push_back(1.0f + static_cast<float>(s) * 0.01f);
	}
	for (uint32_t f = 0; f < clip.frameCount; ++f)
	{
		AnimRootMotionKey key{};
		key.translationX = static_cast<float>(f) * 0.1f;
		key.rotationW = 1.0f;
		clip.rootMotion.push_back(key);
	}
	clip.averageLinearVelocity = 3.0f;
	clip.markers = { AnimClipMarker{ .markerHash = HashJointPath(u8"marker/foot_l"), .time = 0.05f },
		AnimClipMarker{ .markerHash = HashJointPath(u8"marker/foot_r"), .time = 0.08f } };

	const zen::test::TempDirectory scratch{ "ZenSkinnedCookTest_clip" };
	const std::filesystem::path file{
		scratch / "ZenSkinnedCookTest_clip.znasset" };
	ASSERT_TRUE(WriteAnimClipAssetFile(file.u8string().c_str(), Guid::Generate(), clip));

	AnimClipData loaded{};
	ASSERT_TRUE(ReadAnimClipAssetFile(file.u8string().c_str(), loaded));
	std::filesystem::remove(file);

	EXPECT_EQ(loaded.frameRate, clip.frameRate);
	EXPECT_EQ(loaded.frameCount, clip.frameCount);
	EXPECT_EQ(loaded.duration, clip.duration);
	EXPECT_EQ(loaded.jointPathHashes, clip.jointPathHashes);
	EXPECT_EQ(loaded.rotations, clip.rotations);
	EXPECT_EQ(loaded.translations, clip.translations);
	EXPECT_EQ(loaded.scales, clip.scales);
	ASSERT_EQ(loaded.rootMotion.size(), clip.rootMotion.size());
	EXPECT_EQ(0, std::memcmp(loaded.rootMotion.data(), clip.rootMotion.data(),
		clip.rootMotion.size() * sizeof(AnimRootMotionKey)));
	EXPECT_EQ(loaded.averageLinearVelocity, clip.averageLinearVelocity);
	ASSERT_EQ(loaded.markers.size(), clip.markers.size()); // ClipMarker(Field 11)の product 往復
	EXPECT_EQ(0, std::memcmp(loaded.markers.data(), clip.markers.data(),
		clip.markers.size() * sizeof(AnimClipMarker)));
}

//------------------------------------------------------------------
// pathHash: 同一 leaf 名でも path が違えば別 ID
//------------------------------------------------------------------
TEST(SkinnedMeshCookTest, JointPathHashDistinguishesSameLeafNames)
{
	const uint64_t left{ HashJointPath(u8"root/arm_l/hand") };
	const uint64_t right{ HashJointPath(u8"root/arm_r/hand") };
	EXPECT_NE(left, right);
	EXPECT_EQ(left, HashJointPath(u8"root/arm_l/hand")); // 決定性
}
