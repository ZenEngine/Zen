#include <gtest/gtest.h>

#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnMeshCook/MeshStreamingLayout.h>
#include <ZnMeshCook/MeshVertexPack.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMesh/MeshDescriptor.h>
#include <ZnCore/Math/Color.h>
#include <ZnAsset/AssetFile.h>
#include <ZenTesting/TempDirectory.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

// 追加の頂点属性(頂点カラー / UV1。Docs/Design/VertexColorUv1.md)の CPU 側の契約:
// 溶接・接線の再計算・製品の往復と退避/再取得・壊れた入力の拒否・ページ化の除外・簡約・UV 密度・ZMGI v2/v3。
using namespace zen;

namespace
{
	// 2 三角形の四角形(共有辺あり)。cornerColor(t, corner) で角ごとの色、uv1 は角ごとに別の値を入れる。
	template <typename ColorOf>
	MeshDescriptor MakeQuad(ColorOf&& cornerColor, const bool withUv1)
	{
		MeshDescriptor mesh{};
		const MeshPolygonGroupId group{ mesh.AddPolygonGroup(StringView{}, 0) };
		const MeshPointId p0{ mesh.AddPoint(Vector3f{ 0.0f, 0.0f, 0.0f }) };
		const MeshPointId p1{ mesh.AddPoint(Vector3f{ 1.0f, 0.0f, 0.0f }) };
		const MeshPointId p2{ mesh.AddPoint(Vector3f{ 1.0f, 1.0f, 0.0f }) };
		const MeshPointId p3{ mesh.AddPoint(Vector3f{ 0.0f, 1.0f, 0.0f }) };
		const MeshPolygonId triangles[2]{ mesh.AddTriangle(p0, p1, p2, group), mesh.AddTriangle(p0, p2, p3, group) };
		const float uvs[2][3][2]{ { { 0, 0 }, { 1, 0 }, { 1, 1 } }, { { 0, 0 }, { 1, 1 }, { 0, 1 } } };
		for (uint32_t t = 0; t < 2; ++t)
		{
			for (uint32_t corner = 0; corner < 3; ++corner)
			{
				const MeshFaceVertexId faceVertex{ mesh.GetPolygonFaceVertexId(triangles[t], corner) };
				mesh.SetFaceVertexNormal(faceVertex, Vector3f{ 0.0f, 0.0f, 1.0f });
				mesh.SetFaceVertexTexCoord(faceVertex, 0, MeshTexCoord2f{ uvs[t][corner][0], uvs[t][corner][1] });
				if (withUv1)
				{
					// UV1 は UV0 の半分(共有角は同じ値 = 溶接される)。
					mesh.SetFaceVertexTexCoord(faceVertex, 1, MeshTexCoord2f{ uvs[t][corner][0] * 0.5f, uvs[t][corner][1] * 0.5f });
				}
				const LinearColor color{ cornerColor(t, corner) };
				mesh.SetFaceVertexColor(faceVertex, 0, color);
			}
		}
		std::vector<MeshValidationIssue> issues{};
		EXPECT_TRUE(PrepareMeshDescriptorForCook(mesh, &issues));
		return mesh;
	}

	LinearColor White(uint32_t, uint32_t) { return LinearColor{ 1.0f, 1.0f, 1.0f, 1.0f }; }

	// 三角形ごとに違う色(共有辺の角は色だけが違う = 別頂点のまま残るべき)。
	LinearColor PerTriangle(const uint32_t t, uint32_t)
	{
		return t == 0 ? LinearColor{ 1.0f, 0.0f, 0.0f, 1.0f } : LinearColor{ 0.0f, 0.0f, 1.0f, 0.5f };
	}

	RenderMeshBuildOptions AllAttributes()
	{
		RenderMeshBuildOptions options{};
		options.vertexAttributes = kMeshVertexAttributeAll;
		return options;
	}

	// 平らなグリッド(UV0 = 位置の線形)。stripeColumn の頂点列だけ色 = 白、他は黒(共有頂点 = シームなし)。
	RenderMeshData MakeStripeGrid(const uint32_t cells, const uint32_t stripeColumn)
	{
		RenderMeshData mesh{};
		for (uint32_t z = 0; z <= cells; ++z)
		{
			for (uint32_t x = 0; x <= cells; ++x)
			{
				StaticMeshVertex v{};
				v.position[0] = static_cast<float>(x);
				v.position[2] = static_cast<float>(z);
				v.normal[1] = 1.0f;
				v.uv[0] = static_cast<float>(x) / static_cast<float>(cells);
				v.uv[1] = static_cast<float>(z) / static_cast<float>(cells);
				mesh.vertices.push_back(v);
				StaticMeshVertexAttributes attributes{};
				const uint8_t value{ x == stripeColumn ? uint8_t{ 255 } : uint8_t{ 0 } };
				attributes.color0[0] = value;
				attributes.color0[1] = value;
				attributes.color0[2] = value;
				mesh.vertexAttributes.push_back(attributes);
			}
		}
		for (uint32_t z = 0; z < cells; ++z)
		{
			for (uint32_t x = 0; x < cells; ++x)
			{
				const uint32_t i00{ z * (cells + 1) + x };
				const uint32_t i10{ i00 + 1 };
				const uint32_t i01{ i00 + cells + 1 };
				const uint32_t i11{ i01 + 1 };
				mesh.indices.insert(mesh.indices.end(), { i00, i01, i10, i10, i01, i11 });
			}
		}
		mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
		mesh.vertexAttributeFlags = kMeshVertexAttributeColor0;
		mesh.boundsMin = Vector3f{ 0.0f, 0.0f, 0.0f };
		mesh.boundsMax = Vector3f{ static_cast<float>(cells), 0.0f, static_cast<float>(cells) };
		return mesh;
	}

	// LOD0 以外(粗い段)のメッシュレットが参照する頂点のうち、縞(白)の頂点の数。
	uint32_t CountStripeVerticesInCoarseClusters(const RenderMeshData& mesh)
	{
		const uint32_t lod0Count{ mesh.meshletLods.empty() ? 0u : mesh.meshletLods[0].meshletCount };
		uint32_t count{ 0 };
		for (size_t m = lod0Count; m < mesh.meshlets.size(); ++m)
		{
			const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
			const uint32_t vertexCount{ meshlet.counts & 0xFFu }; // counts = vertexCount | triCount<<8 | materialSlot<<16
			for (uint32_t v = 0; v < vertexCount; ++v)
			{
				const uint32_t vertex{ mesh.meshletVertices[meshlet.vertexOffset + v] };
				count += mesh.vertexAttributes[vertex].color0[0] == 255 ? 1u : 0u;
			}
		}
		return count;
	}
}

// 要求しない(既定)= 従来どおり追加属性を持たない。白だけの色も「持たない」。
TEST(MeshVertexAttributes, NotRequestedOrAllWhiteProducesNoStream)
{
	const MeshDescriptor colored{ MakeQuad(PerTriangle, true) };
	const RenderMeshData plain{ BuildRenderMesh(colored) };
	EXPECT_TRUE(plain.vertexAttributes.empty());
	EXPECT_EQ(plain.vertexAttributeFlags, 0u);
	EXPECT_EQ(plain.vertices.size(), 4u) << "色を運ばないなら共有辺は溶接される(従来どおり)";

	const MeshDescriptor white{ MakeQuad(White, false) };
	const RenderMeshData whiteMesh{ BuildRenderMesh(white, nullptr, AllAttributes()) };
	EXPECT_TRUE(whiteMesh.vertexAttributes.empty()) << "全角が白の色 + UV1 なし = ストリームを作らない";
	EXPECT_EQ(whiteMesh.vertexAttributeFlags, 0u);
	EXPECT_EQ(whiteMesh.vertices.size(), 4u);
}

// 色だけが違う共有辺の角は別頂点のまま残る。値は量子化(RGBA8)して運ぶ。
TEST(MeshVertexAttributes, WeldKeepsCornersThatDifferOnlyInColor)
{
	const MeshDescriptor colored{ MakeQuad(PerTriangle, true) };
	const RenderMeshData mesh{ BuildRenderMesh(colored, nullptr, AllAttributes()) };
	ASSERT_EQ(mesh.vertexAttributes.size(), mesh.vertices.size());
	EXPECT_EQ(mesh.vertexAttributeFlags, kMeshVertexAttributeAll);
	EXPECT_EQ(mesh.vertices.size(), 6u) << "共有辺の 2 角が色違いで分かれていない";
	for (size_t i = 0; i < mesh.indices.size(); ++i)
	{
		const StaticMeshVertexAttributes& attributes{ mesh.vertexAttributes[mesh.indices[i]] };
		const StaticMeshVertex& vertex{ mesh.vertices[mesh.indices[i]] };
		const bool firstTriangle{ i < 3 };
		EXPECT_EQ(attributes.color0[0], firstTriangle ? 255 : 0);
		EXPECT_EQ(attributes.color0[2], firstTriangle ? 0 : 255);
		EXPECT_EQ(attributes.color0[3], firstTriangle ? 255 : 128);
		EXPECT_FLOAT_EQ(attributes.uv1[0], vertex.uv[0] * 0.5f);
		EXPECT_FLOAT_EQ(attributes.uv1[1], vertex.uv[1] * 0.5f);
	}
}

// 接線の再計算(cook の既定)は再溶接しても属性を index ごとに保つ。
TEST(MeshVertexAttributes, RecomputeTangentsCarriesAttributes)
{
	const MeshDescriptor colored{ MakeQuad(PerTriangle, true) };
	RenderMeshData mesh{ BuildRenderMesh(colored, nullptr, AllAttributes()) };
	std::vector<StaticMeshVertexAttributes> before{};
	for (const uint32_t index : mesh.indices)
	{
		before.push_back(mesh.vertexAttributes[index]);
	}
	RecomputeTangentsMikkTSpace(mesh);
	ASSERT_EQ(mesh.vertexAttributes.size(), mesh.vertices.size());
	for (size_t i = 0; i < mesh.indices.size(); ++i)
	{
		EXPECT_EQ(std::memcmp(&mesh.vertexAttributes[mesh.indices[i]], &before[i], sizeof(StaticMeshVertexAttributes)), 0) << i;
	}
}

// 製品の往復・退避・再取得(退避後の span が宙に浮かない / 再取得で値が戻る)。
TEST(MeshVertexAttributes, ProductRoundTripEvictAndAdopt)
{
	const MeshDescriptor colored{ MakeQuad(PerTriangle, true) };
	RenderMeshData mesh{ BuildRenderMesh(colored, nullptr, AllAttributes()) };
	BuildMeshlets(mesh);
	const zen::test::TempDirectory scratch{ "ZenMeshVertexAttributes" };
	const std::filesystem::path file{ scratch / "attributes.znasset" };
	std::string error;
	MeshWriteOptions writeOptions{};
	writeOptions.outError = &error;
	ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), mesh, writeOptions)) << error;

	LoadedRenderMesh loaded{};
	ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
	ASSERT_EQ(loaded.view.vertexAttributes.size(), mesh.vertexAttributes.size());
	EXPECT_EQ(loaded.view.vertexAttributeFlags, kMeshVertexAttributeAll);
	EXPECT_EQ(std::memcmp(loaded.view.vertexAttributes.data(), mesh.vertexAttributes.data(),
		mesh.vertexAttributes.size() * sizeof(StaticMeshVertexAttributes)), 0);

	loaded.EvictRenderBulk();
	EXPECT_TRUE(loaded.view.vertexAttributes.empty()) << "退避後に解放済みのバッファを指している";
	EXPECT_EQ(loaded.view.vertexAttributeFlags, kMeshVertexAttributeAll) << "「持つ」は退避後も真";

	LoadedRenderMesh fresh{};
	ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), fresh));
	loaded.AdoptRenderBulkFrom(fresh);
	ASSERT_EQ(loaded.view.vertexAttributes.size(), mesh.vertexAttributes.size()) << "再取得で追加属性が戻らない";
	EXPECT_EQ(std::memcmp(loaded.view.vertexAttributes.data(), mesh.vertexAttributes.data(),
		mesh.vertexAttributes.size() * sizeof(StaticMeshVertexAttributes)), 0);
	EXPECT_TRUE(fresh.view.vertexAttributes.empty());
}

// 詰めた頂点の製品(Docs/Design/MeshVertexCompression.md 段 A): 頂点の bulk は GPU に置く形そのまま = 実行時が fp32 から詰めるのと同じバイト列。
// fp32 の製品より小さく、退避・再取得で span が戻り、fp32 への復号は量子化の刻みの内に収まる。
TEST(MeshVertexAttributes, PackedVertexStreamProductMatchesRuntimePackingAndDecodes)
{
	const MeshDescriptor colored{ MakeQuad(PerTriangle, true) };
	RenderMeshData mesh{ BuildRenderMesh(colored, nullptr, AllAttributes()) };
	BuildMeshlets(mesh);
	const zen::test::TempDirectory scratch{ "ZenMeshVertexPacked" };
	const std::filesystem::path packedFile{ scratch / "packed.znasset" };
	const std::filesystem::path plainFile{ scratch / "plain.znasset" };
	std::string error;
	MeshWriteOptions packedOptions{};
	packedOptions.outError = &error;
	packedOptions.packVertexStream = true;
	ASSERT_TRUE(WriteMeshAssetFile(packedFile.u8string().c_str(), Guid::Generate(), mesh, packedOptions)) << error;
	MeshWriteOptions plainOptions{};
	plainOptions.outError = &error;
	ASSERT_TRUE(WriteMeshAssetFile(plainFile.u8string().c_str(), Guid::Generate(), mesh, plainOptions)) << error;
	EXPECT_LT(std::filesystem::file_size(packedFile), std::filesystem::file_size(plainFile)) << "詰めた製品が fp32 の製品より小さくない";

	// 実行時が fp32 から作るバイト列(同じ関数)。
	std::vector<std::byte> expected{};
	MeshVertexQuantization quant{};
	bool hasFoliage{ false };
	BuildPackedMeshVertexStream(mesh.View(), expected, quant, hasFoliage);
	ASSERT_EQ(expected.size(), kPackedMeshVertexHeaderBytes + mesh.vertices.size() * (kPackedMeshVertexStride + kPackedMeshVertexAttributeStride));

	LoadedRenderMesh loaded{};
	ASSERT_TRUE(ReadMeshAssetFile(packedFile.u8string().c_str(), loaded));
	EXPECT_TRUE(loaded.view.vertices.empty()) << "詰めた製品が fp32 の頂点も持っている";
	EXPECT_TRUE(loaded.view.vertexAttributes.empty()) << "追加属性は頂点の bulk の中のはず";
	EXPECT_EQ(loaded.view.vertexAttributeFlags, kMeshVertexAttributeAll) << "「持つ」は製品に残る";
	EXPECT_EQ(loaded.view.packedVertexCount, static_cast<uint32_t>(mesh.vertices.size()));
	ASSERT_EQ(loaded.view.packedVertexStream.size(), expected.size());
	EXPECT_EQ(std::memcmp(loaded.view.packedVertexStream.data(), expected.data(), expected.size()), 0)
		<< "cook が詰めた頂点が、実行時が fp32 から詰めるバイト列と違う";
	EXPECT_EQ(loaded.view.indices.size(), mesh.indices.size());
	EXPECT_EQ(loaded.view.meshlets.size(), mesh.meshlets.size());

	// 退避 → 再取得で span が戻る(宙に浮かない)。
	loaded.EvictRenderBulk();
	EXPECT_TRUE(loaded.view.packedVertexStream.empty()) << "退避後に解放済みのバッファを指している";
	LoadedRenderMesh fresh{};
	ASSERT_TRUE(ReadMeshAssetFile(packedFile.u8string().c_str(), fresh));
	loaded.AdoptRenderBulkFrom(fresh);
	ASSERT_EQ(loaded.view.packedVertexStream.size(), expected.size()) << "再取得で詰めた頂点が戻らない";
	EXPECT_EQ(std::memcmp(loaded.view.packedVertexStream.data(), expected.data(), expected.size()), 0);
	EXPECT_TRUE(fresh.view.packedVertexStream.empty());

	// fp32 への復号(道具・テストの読み方): 位置は刻みの内、法線は 0.1° 以内、UV は half の精度、追加属性は 8 bit / half で一致。
	RenderMeshData decoded{};
	ASSERT_TRUE(ReadMeshAssetFile(packedFile.u8string().c_str(), decoded));
	ASSERT_EQ(decoded.vertices.size(), mesh.vertices.size());
	ASSERT_EQ(decoded.vertexAttributes.size(), mesh.vertexAttributes.size());
	EXPECT_EQ(decoded.vertexAttributeFlags, kMeshVertexAttributeAll);
	for (size_t v = 0; v < mesh.vertices.size(); ++v)
	{
		for (uint32_t axis = 0; axis < 3; ++axis)
		{
			EXPECT_NEAR(decoded.vertices[v].position[axis], mesh.vertices[v].position[axis], quant.step) << "頂点 " << v;
		}
		const float dot{ decoded.vertices[v].normal[0] * mesh.vertices[v].normal[0] + decoded.vertices[v].normal[1] * mesh.vertices[v].normal[1]
			+ decoded.vertices[v].normal[2] * mesh.vertices[v].normal[2] };
		EXPECT_GT(dot, 0.999998f) << "頂点 " << v << " の法線が 0.1° より離れた";
		EXPECT_NEAR(decoded.vertices[v].uv[0], mesh.vertices[v].uv[0], 1.0e-3f);
		EXPECT_NEAR(decoded.vertices[v].uv[1], mesh.vertices[v].uv[1], 1.0e-3f);
		EXPECT_EQ(std::memcmp(decoded.vertexAttributes[v].color0, mesh.vertexAttributes[v].color0, 4), 0);
		EXPECT_NEAR(decoded.vertexAttributes[v].uv1[0], mesh.vertexAttributes[v].uv1[0], 1.0e-3f);
		EXPECT_NEAR(decoded.vertexAttributes[v].uv1[1], mesh.vertexAttributes[v].uv1[1], 1.0e-3f);
		if (mesh.vertices[v].tangent[3] != 0.0f)
		{
			const float tangentDot{ decoded.vertices[v].tangent[0] * mesh.vertices[v].tangent[0] + decoded.vertices[v].tangent[1] * mesh.vertices[v].tangent[1]
				+ decoded.vertices[v].tangent[2] * mesh.vertices[v].tangent[2] };
			EXPECT_GT(tangentDot, 0.9999f) << "頂点 " << v << " の接線";
			EXPECT_EQ(decoded.vertices[v].tangent[3], mesh.vertices[v].tangent[3]) << "頂点 " << v << " の向き";
		}
	}
}

// 頂点と数が合わない追加属性・未知のビットは書かない(壊れた製品を作らない)。
TEST(MeshVertexAttributes, MismatchedStreamIsRejectedOnWrite)
{
	const MeshDescriptor colored{ MakeQuad(PerTriangle, true) };
	RenderMeshData mesh{ BuildRenderMesh(colored, nullptr, AllAttributes()) };
	const zen::test::TempDirectory scratch{ "ZenMeshVertexAttributesBad" };
	MeshWriteOptions writeOptions{};

	RenderMeshData shortStream{ mesh };
	shortStream.vertexAttributes.pop_back();
	EXPECT_FALSE(WriteMeshAssetFile((scratch / "short.znasset").u8string().c_str(), Guid::Generate(), shortStream, writeOptions));

	RenderMeshData unknownFlag{ mesh };
	unknownFlag.vertexAttributeFlags |= 1u << 7;
	EXPECT_FALSE(WriteMeshAssetFile((scratch / "flag.znasset").u8string().c_str(), Guid::Generate(), unknownFlag, writeOptions));
}

// 追加属性を持つメッシュはページ化しない(ページの頂点は 16B パックだけ。VertexColorUv1.md §4)。
TEST(MeshVertexAttributes, MeshWithAttributesIsNotPaged)
{
	RenderMeshData mesh{ MakeStripeGrid(128, 64) };
	BuildMeshlets(mesh);
	MeshStreamingBuildOptions options{};
	options.rootBudgetBytes = 8u * 1024u;
	MeshStreamingLayout layout{};
	ASSERT_TRUE(BuildMeshStreamingLayout(mesh, options, layout));
	EXPECT_FALSE(layout.paged);

	RenderMeshData plain{ MakeStripeGrid(128, 64) };
	plain.vertexAttributes.clear();
	plain.vertexAttributeFlags = 0;
	BuildMeshlets(plain);
	MeshStreamingLayout plainLayout{};
	ASSERT_TRUE(BuildMeshStreamingLayout(plain, options, plainLayout));
	EXPECT_TRUE(plainLayout.paged) << "前提: 同じ形で追加属性が無ければページ化される";
}

// 簡約は色を見る: 平らで UV が線形のグリッドに 1 列だけ白い縞。形と UV だけを見る簡約は縞の頂点を真っ先に消す
// (誤差 0)。色を見る簡約は粗い段でも縞を残す。
TEST(MeshVertexAttributes, SimplificationKeepsColorFeatures)
{
	RenderMeshData mesh{ MakeStripeGrid(64, 31) };
	BuildMeshlets(mesh);
	ASSERT_GT(mesh.meshlets.size(), mesh.meshletLods[0].meshletCount) << "前提: 粗い段がある";
	// 比較の基準: 同じメッシュで flags = 0(色を見ない簡約)。数えるために属性の配列は残す。
	RenderMeshData blind{ MakeStripeGrid(64, 31) };
	blind.vertexAttributeFlags = 0;
	BuildMeshlets(blind);
	const uint32_t withColor{ CountStripeVerticesInCoarseClusters(mesh) };
	const uint32_t withoutColor{ CountStripeVerticesInCoarseClusters(blind) };
	std::printf("[vertexattributes] 粗い段の縞の頂点: 色を見る %u / 見ない %u\n", withColor, withoutColor);
	EXPECT_GT(withColor, withoutColor * 2u) << "色を見る簡約が縞を残していない";
}

// 集合体 cook は頂点を足すので追加属性を持たない(不変条件の守り)。
TEST(MeshVertexAttributes, AggregateBuildDropsAttributes)
{
	RenderMeshData mesh{ MakeStripeGrid(16, 8) };
	BuildMeshlets(mesh, MeshletBuildOptions{ .aggregateGeometry = true });
	EXPECT_TRUE(mesh.vertexAttributes.empty());
	EXPECT_EQ(mesh.vertexAttributeFlags, 0u);
}

// UV 密度: UV0 と UV1 は別々に求める(混ぜない。どちらを使うかはマテリアルがテクスチャごとに知っている)。
// まとめるとき(どちらで読むか分からないテクスチャ)は、0 = 不明が正の値を上書きしない。両方正なら低い方。
TEST(MeshVertexAttributes, UvDensityCombinesUv0AndUv1)
{
	EXPECT_EQ(CombineUvSetDensities(0.0f, 0.0f), 0.0f);
	EXPECT_EQ(CombineUvSetDensities(2.0f, 0.0f), 2.0f);
	EXPECT_EQ(CombineUvSetDensities(0.0f, 3.0f), 3.0f);
	EXPECT_EQ(CombineUvSetDensities(2.0f, 0.5f), 0.5f);
	EXPECT_EQ(CombineUvSetDensities(0.5f, 2.0f), 0.5f);

	// UV1 = UV0 の半分 → UV1 の密度は半分。UV0 の密度は UV1 の有無で変わらない。
	const MeshDescriptor colored{ MakeQuad(PerTriangle, true) };
	const RenderMeshData withUv1{ BuildRenderMesh(colored, nullptr, AllAttributes()) };
	RenderMeshData uv0Only{ withUv1 };
	uv0Only.vertexAttributeFlags = kMeshVertexAttributeColor0;
	const std::vector<float> uv1Density{ ComputeSubMeshUv1Density(withUv1) };
	const std::vector<float> uv0Density{ ComputeSubMeshUvDensity(uv0Only) };
	ASSERT_EQ(uv1Density.size(), 1u);
	ASSERT_GT(uv0Density[0], 0.0f);
	EXPECT_NEAR(uv1Density[0], uv0Density[0] * 0.5f, 1.0e-5f);
	EXPECT_EQ(ComputeSubMeshUvDensity(withUv1)[0], uv0Density[0]) << "UV0 の密度に UV1 を混ぜない";
	EXPECT_EQ(ComputeSubMeshUv1Density(uv0Only)[0], 0.0f) << "UV1 を持たない = 不明";

	// UV1 が退化(全頂点同じ値)= UV1 は不明。UV0 の密度は変わらない。
	RenderMeshData degenerateUv1{ withUv1 };
	for (StaticMeshVertexAttributes& attributes : degenerateUv1.vertexAttributes)
	{
		attributes.uv1[0] = 0.25f;
		attributes.uv1[1] = 0.25f;
	}
	EXPECT_NEAR(ComputeSubMeshUvDensity(degenerateUv1)[0], uv0Density[0], 1.0e-6f);
	EXPECT_EQ(ComputeSubMeshUv1Density(degenerateUv1)[0], 0.0f);

	// サブメッシュの箱: そのサブメッシュの index が指す頂点だけから(min xyz・max xyz)。
	const std::vector<float> bounds{ ComputeSubMeshBounds(withUv1) };
	ASSERT_EQ(bounds.size(), 6u);
	for (int32_t axis{ 0 }; axis < 3; ++axis)
	{
		EXPECT_FLOAT_EQ(bounds[axis], withUv1.boundsMin[axis]);
		EXPECT_FLOAT_EQ(bounds[3 + axis], withUv1.boundsMax[axis]);
	}
}

// ZMGI: v3 は追加属性を往復する。v2(末尾ブロック無し)は「持たない」として読める。壊れたブロックは拒否。
TEST(MeshVertexAttributes, ImportedGeometryVersion3RoundTripAndVersion2)
{
	const MeshDescriptor colored{ MakeQuad(PerTriangle, true) };
	const RenderMeshData mesh{ BuildRenderMesh(colored, nullptr, AllAttributes()) };
	const std::vector<std::byte> blob{ BuildImportedMeshGeometry(mesh) };
	RenderMeshData parsed{};
	ASSERT_TRUE(ParseImportedMeshGeometry(Span<const std::byte>{ blob.data(), blob.size() }, parsed));
	EXPECT_EQ(parsed.vertexAttributeFlags, kMeshVertexAttributeAll);
	ASSERT_EQ(parsed.vertexAttributes.size(), mesh.vertexAttributes.size());
	EXPECT_EQ(std::memcmp(parsed.vertexAttributes.data(), mesh.vertexAttributes.data(),
		mesh.vertexAttributes.size() * sizeof(StaticMeshVertexAttributes)), 0);

	// v2 = v3 のブロックを外して版を 2 にしたもの(追加属性なしのメッシュで作る)。
	const RenderMeshData plain{ BuildRenderMesh(colored) };
	std::vector<std::byte> v2{ BuildImportedMeshGeometry(plain) };
	v2.resize(v2.size() - 8);
	const uint16_t version2{ 2 };
	std::memcpy(v2.data() + 4, &version2, sizeof(version2));
	RenderMeshData parsedV2{};
	ASSERT_TRUE(ParseImportedMeshGeometry(Span<const std::byte>{ v2.data(), v2.size() }, parsedV2));
	EXPECT_TRUE(parsedV2.vertexAttributes.empty());
	EXPECT_EQ(parsedV2.vertices.size(), plain.vertices.size());

	// 未知のビット・切り詰めは拒否。
	std::vector<std::byte> unknown{ blob };
	const size_t blockStart{ blob.size() - 8 - mesh.vertexAttributes.size() * sizeof(StaticMeshVertexAttributes) };
	unknown[blockStart] |= std::byte{ 0x80 };
	EXPECT_FALSE(ParseImportedMeshGeometry(Span<const std::byte>{ unknown.data(), unknown.size() }, parsed));
	std::vector<std::byte> truncated{ blob };
	truncated.resize(truncated.size() - 4);
	EXPECT_FALSE(ParseImportedMeshGeometry(Span<const std::byte>{ truncated.data(), truncated.size() }, parsed));
}
