#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshCook.products.generated.h>
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshElements.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <mikktspace.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <cfloat>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		// StaticMeshVertex の完全一致(ビット等価)ハッシュ/比較。48B 連続・パディング無しが前提。
		struct StaticMeshVertexHash final
		{
			[[nodiscard]] size_t operator()(const StaticMeshVertex& v) const noexcept
			{
				const unsigned char* bytes{ reinterpret_cast<const unsigned char*>(&v) };
				size_t hash{ 1469598103934665603ull }; // FNV-1a
				for (size_t i = 0; i < sizeof(StaticMeshVertex); ++i)
				{
					hash ^= bytes[i];
					hash *= 1099511628211ull;
				}
				return hash;
			}
		};
		struct StaticMeshVertexEqual final
		{
			[[nodiscard]] bool operator()(const StaticMeshVertex& a, const StaticMeshVertex& b) const noexcept
			{
				return std::memcmp(&a, &b, sizeof(StaticMeshVertex)) == 0;
			}
		};

		// MikkTSpace 入力(正典三角形化済みコーナー列)。接線は **weld 前の face-vertex(コーナー)粒度**で
		// 計算する(MikkTSpace の契約 =「レンダリングに使う三角形そのもの」を入力にする。溶接後だと
		// ミラー UV シームの handedness 分割が失われる)。
		struct TangentGenMesh final
		{
			uint32_t triangleCount{ 0 };
			const float* positions{ nullptr }; // 3 float / corner
			const float* normals{ nullptr };   // 3 float / corner
			const float* uvs{ nullptr };       // 2 float / corner
			float* tangents{ nullptr };        // 4 float / corner(xyz + handedness ±1)
		};

		int MikkGetNumFaces(const SMikkTSpaceContext* context)
		{
			return static_cast<int>(static_cast<const TangentGenMesh*>(context->m_pUserData)->triangleCount);
		}

		int MikkGetNumVerticesOfFace(const SMikkTSpaceContext*, const int)
		{
			return 3;
		}

		void MikkGetPosition(const SMikkTSpaceContext* context, float out[], const int face, const int vert)
		{
			const TangentGenMesh& gen{ *static_cast<const TangentGenMesh*>(context->m_pUserData) };
			std::memcpy(out, &gen.positions[(static_cast<size_t>(face) * 3 + vert) * 3], 3 * sizeof(float));
		}

		void MikkGetNormal(const SMikkTSpaceContext* context, float out[], const int face, const int vert)
		{
			const TangentGenMesh& gen{ *static_cast<const TangentGenMesh*>(context->m_pUserData) };
			std::memcpy(out, &gen.normals[(static_cast<size_t>(face) * 3 + vert) * 3], 3 * sizeof(float));
		}

		void MikkGetTexCoord(const SMikkTSpaceContext* context, float out[], const int face, const int vert)
		{
			const TangentGenMesh& gen{ *static_cast<const TangentGenMesh*>(context->m_pUserData) };
			std::memcpy(out, &gen.uvs[(static_cast<size_t>(face) * 3 + vert) * 2], 2 * sizeof(float));
		}

		void MikkSetTSpaceBasic(
			const SMikkTSpaceContext* context, const float tangent[], const float sign, const int face, const int vert)
		{
			TangentGenMesh& gen{ *static_cast<TangentGenMesh*>(context->m_pUserData) };
			float* out{ &gen.tangents[(static_cast<size_t>(face) * 3 + vert) * 4] };
			out[0] = tangent[0];
			out[1] = tangent[1];
			out[2] = tangent[2];
			out[3] = sign; // bitangent = sign · cross(normal, tangent)
		}
	}
}

namespace zen
{
	bool PrepareMeshDescriptorForCook(MeshDescriptor& mesh, std::vector<MeshValidationIssue>* outIssues)
	{
		if (outIssues)
		{
			outIssues->clear();
		}

		// 1) topology / 属性整合 / 非有限値の検証。Validate は接続情報も確定する
		//    (= これ以降 topology を変えない限り const 読みは並列安全)。
		std::vector<MeshValidationIssue> issues{};
		const bool topologyValid{ mesh.Validate(&issues) };
		if (outIssues)
		{
			outIssues->insert(outIssues->end(), issues.begin(), issues.end());
		}
		if (!topologyValid)
		{
			return false;
		}

		// 2) 不足している法線は生成する(欠落を固定値 (0,0,1) で置き換えると「インポート成功後に
		//    壊れたライティング」として発覚するため、ここで生成 or 明示的失敗に一本化する)。
		const MeshAttributeChannel<Vector3f>& normals{ mesh.FaceVertexAttributes().normals };
		if (!normals.IsComplete())
		{
			mesh.ComputeFaceVertexNormals();
		}
		if (!mesh.FaceVertexAttributes().normals.IsComplete())
		{
			if (outIssues)
			{
				MeshValidationIssue issue{};
				issue.severity = MeshValidationSeverity::Error;
				issue.code = MeshValidationCode::MissingRequiredAttribute;
				issue.message = u8"FaceVertex normals are incomplete after generation.";
				outIssues->push_back(issue);
			}
			return false;
		}
		return true;
	}

	RenderMeshData BuildRenderMesh(const MeshDescriptor& mesh, std::vector<MeshValidationIssue>* outIssues)
	{
		RenderMeshData out{};

		// 1) 正典三角形化(MeshDescriptor::BuildTriangles = earcut)から**コーナー属性列**を作る
		//    (weld 前の face-vertex 粒度)。index buffer / MikkTSpace / meshlet 入力は全て
		//    この同一の三角形列を消費する(三角形化の二重実装を持たない)。
		std::vector<MeshPolygonId> nonSimplePolygons{};
		const std::vector<MeshTriangle> triangles{
			mesh.BuildTriangles(MeshWindingOrder::CounterClockwise, &nonSimplePolygons) };
		if (outIssues)
		{
			for (const MeshPolygonId polygon : nonSimplePolygons)
			{
				MeshValidationIssue issue{};
				issue.severity = MeshValidationSeverity::Warning;
				issue.code = MeshValidationCode::NonSimplePolygon;
				issue.elementIndex = polygon.GetValue();
				issue.message = u8"Polygon is not simple (earcut failed); fan triangulation fallback was used.";
				outIssues->push_back(issue);
			}
		}

		const uint32_t groupCount{ static_cast<uint32_t>(mesh.GetPolygonGroupCount()) };
		const uint32_t triangleCount{ static_cast<uint32_t>(triangles.size()) };
		const uint32_t cornerCount{ triangleCount * 3 };
		std::vector<uint32_t> triGroup{};     // 三角形 → polygon group(submesh 集約用)
		std::vector<float> cornerPositions{}; // 3 float / corner
		std::vector<float> cornerNormals{};   // 3 float / corner
		std::vector<float> cornerUvs{};       // 2 float / corner
		triGroup.reserve(triangleCount);
		cornerPositions.reserve(static_cast<size_t>(cornerCount) * 3);
		cornerNormals.reserve(static_cast<size_t>(cornerCount) * 3);
		cornerUvs.reserve(static_cast<size_t>(cornerCount) * 2);
		bool anyUv{ false };

		for (const MeshTriangle& triangle : triangles)
		{
			const MeshPolygon& polygon{ mesh.GetPolygon(triangle.sourcePolygon) };
			const uint32_t group{ polygon.polygonGroup.IsValid() ? polygon.polygonGroup.GetValue() : groupCount };
			triGroup.push_back(group);
			const MeshFaceVertexId corners[3]{ triangle.faceVertex0, triangle.faceVertex1, triangle.faceVertex2 };
			for (const MeshFaceVertexId faceVertex : corners)
			{
				const Vector3f position{ mesh.GetPointPosition(mesh.GetFaceVertexPoint(faceVertex)) };
				// 法線は PrepareMeshDescriptorForCook() が生成済みの前提。欠落時のフォールバックは
				// API を単体で叩いたときの安全網でしかない(cook 経路では到達しない)。
				const Vector3f normal{ mesh.HasFaceVertexNormal(faceVertex)
					? mesh.GetFaceVertexNormal(faceVertex) : Vector3f{ 0.0f, 0.0f, 1.0f } };
				cornerPositions.insert(cornerPositions.end(),
					{ position.GetX(), position.GetY(), position.GetZ() });
				cornerNormals.insert(cornerNormals.end(), { normal.GetX(), normal.GetY(), normal.GetZ() });
				if (mesh.HasFaceVertexTexCoord(faceVertex, 0))
				{
					const MeshTexCoord2f uv{ mesh.GetFaceVertexTexCoord(faceVertex, 0) };
					cornerUvs.insert(cornerUvs.end(), { uv.u, uv.v });
					anyUv = true;
				}
				else
				{
					cornerUvs.insert(cornerUvs.end(), { 0.0f, 0.0f });
				}
			}
		}

		// 2) MikkTSpace 接線(コーナー粒度)。ノーマルマップのベイカー(Substance 等)と同一の接空間 =
		//    synced workflow。UV が 1 つも無いメッシュは接線なし(w=0)のまま = シェーダは
		//    cotangent frame へフォールバックする。
		std::vector<float> cornerTangents(static_cast<size_t>(cornerCount) * 4, 0.0f);
		if (anyUv && triangleCount > 0)
		{
			TangentGenMesh gen{};
			gen.triangleCount = triangleCount;
			gen.positions = cornerPositions.data();
			gen.normals = cornerNormals.data();
			gen.uvs = cornerUvs.data();
			gen.tangents = cornerTangents.data();

			SMikkTSpaceInterface mikkInterface{};
			mikkInterface.m_getNumFaces = &MikkGetNumFaces;
			mikkInterface.m_getNumVerticesOfFace = &MikkGetNumVerticesOfFace;
			mikkInterface.m_getPosition = &MikkGetPosition;
			mikkInterface.m_getNormal = &MikkGetNormal;
			mikkInterface.m_getTexCoord = &MikkGetTexCoord;
			mikkInterface.m_setTSpaceBasic = &MikkSetTSpaceBasic;

			SMikkTSpaceContext context{};
			context.m_pInterface = &mikkInterface;
			context.m_pUserData = &gen;
			genTangSpaceDefault(&context); // 失敗(false)時は 0 のまま = 接線なしへ縮退
		}

		float minX{ FLT_MAX }, minY{ FLT_MAX }, minZ{ FLT_MAX };
		float maxX{ -FLT_MAX }, maxY{ -FLT_MAX }, maxZ{ -FLT_MAX };

		// 3) コーナーを (pos,normal,uv,tangent) 完全一致で溶接する。corner index → 溶接後の頂点 index。
		//    同位置でも normal/uv/tangent が違えば別頂点として残る(UVシーム/ハードエッジ/handedness 分割を保持)。
		std::vector<uint32_t> remap(cornerCount);
		std::unordered_map<StaticMeshVertex, uint32_t, StaticMeshVertexHash, StaticMeshVertexEqual> uniqueVertices{};
		uniqueVertices.reserve(cornerCount);

		for (uint32_t i = 0; i < cornerCount; ++i)
		{
			StaticMeshVertex vertex{};
			std::memcpy(vertex.position, &cornerPositions[static_cast<size_t>(i) * 3], sizeof(vertex.position));
			std::memcpy(vertex.normal, &cornerNormals[static_cast<size_t>(i) * 3], sizeof(vertex.normal));
			std::memcpy(vertex.uv, &cornerUvs[static_cast<size_t>(i) * 2], sizeof(vertex.uv));
			std::memcpy(vertex.tangent, &cornerTangents[static_cast<size_t>(i) * 4], sizeof(vertex.tangent));

			const auto [it, inserted]{ uniqueVertices.try_emplace(vertex, static_cast<uint32_t>(out.vertices.size())) };
			if (inserted)
			{
				out.vertices.push_back(vertex);
			}
			remap[i] = it->second;

			minX = vertex.position[0] < minX ? vertex.position[0] : minX;
			minY = vertex.position[1] < minY ? vertex.position[1] : minY;
			minZ = vertex.position[2] < minZ ? vertex.position[2] : minZ;
			maxX = vertex.position[0] > maxX ? vertex.position[0] : maxX;
			maxY = vertex.position[1] > maxY ? vertex.position[1] : maxY;
			maxZ = vertex.position[2] > maxZ ? vertex.position[2] : maxZ;
		}

		// 4) polygon group ごとに三角形を集約して submesh にする(無効グループは末尾の既定 submesh)。
		//    index は溶接後の頂点を指す(remap)。三角形順は 1) の正典三角形化と同一。
		std::vector<std::vector<uint32_t>> indicesByGroup(static_cast<size_t>(groupCount) + 1);
		for (uint32_t t = 0; t < triangleCount; ++t)
		{
			std::vector<uint32_t>& indices{ indicesByGroup[triGroup[t]] };
			indices.push_back(remap[static_cast<size_t>(t) * 3 + 0]);
			indices.push_back(remap[static_cast<size_t>(t) * 3 + 1]);
			indices.push_back(remap[static_cast<size_t>(t) * 3 + 2]);
		}

		for (uint32_t group = 0; group < indicesByGroup.size(); ++group)
		{
			const std::vector<uint32_t>& groupIndices{ indicesByGroup[group] };
			if (groupIndices.empty())
			{
				continue;
			}
			out.subMeshes.push_back(StaticMeshSubMesh{
				.firstIndex = static_cast<uint32_t>(out.indices.size()),
				.indexCount = static_cast<uint32_t>(groupIndices.size()),
				.materialSlot = group,
			});
			out.indices.insert(out.indices.end(), groupIndices.begin(), groupIndices.end());
		}

		if (cornerCount > 0)
		{
			out.boundsMin = Vector3f{ minX, minY, minZ };
			out.boundsMax = Vector3f{ maxX, maxY, maxZ };
		}
		return out;
	}

	void RecomputeTangentsMikkTSpace(RenderMeshData& mesh)
	{
		// 接線は派生データ = cook が毎回作り直す(既定)。ZMGI の値は useImportedTangents 用の
		// 持ち込みでしかない。契約・制約はヘッダのコメント参照(static 専用/submesh 範囲保存)。
		const uint32_t indexCount{ static_cast<uint32_t>(mesh.indices.size()) };
		const uint32_t triangleCount{ indexCount / 3 };
		if (triangleCount == 0 || mesh.vertices.empty())
		{
			return;
		}

		// UV が全て (0,0) なら接線なし(w=0)へ揃えて終了(BuildRenderMesh の anyUv 契約と同じ)。
		bool anyUv{ false };
		for (const StaticMeshVertex& vertex : mesh.vertices)
		{
			if (vertex.uv[0] != 0.0f || vertex.uv[1] != 0.0f)
			{
				anyUv = true;
				break;
			}
		}

		// 1) index 列をコーナー展開する(MikkTSpace は「レンダリングに使う三角形そのもの」が入力の契約。
		//    溶接済み頂点のままだと UV ミラーシームの handedness 分割が作れない)。
		std::vector<float> cornerPositions(static_cast<size_t>(indexCount) * 3);
		std::vector<float> cornerNormals(static_cast<size_t>(indexCount) * 3);
		std::vector<float> cornerUvs(static_cast<size_t>(indexCount) * 2);
		std::vector<float> cornerTangents(static_cast<size_t>(indexCount) * 4, 0.0f);
		for (uint32_t i = 0; i < indexCount; ++i)
		{
			const StaticMeshVertex& vertex{ mesh.vertices[mesh.indices[i]] };
			std::memcpy(&cornerPositions[static_cast<size_t>(i) * 3], vertex.position, sizeof(vertex.position));
			std::memcpy(&cornerNormals[static_cast<size_t>(i) * 3], vertex.normal, sizeof(vertex.normal));
			std::memcpy(&cornerUvs[static_cast<size_t>(i) * 2], vertex.uv, sizeof(vertex.uv));
		}

		if (anyUv)
		{
			TangentGenMesh gen{};
			gen.triangleCount = triangleCount;
			gen.positions = cornerPositions.data();
			gen.normals = cornerNormals.data();
			gen.uvs = cornerUvs.data();
			gen.tangents = cornerTangents.data();

			SMikkTSpaceInterface mikkInterface{};
			mikkInterface.m_getNumFaces = &MikkGetNumFaces;
			mikkInterface.m_getNumVerticesOfFace = &MikkGetNumVerticesOfFace;
			mikkInterface.m_getPosition = &MikkGetPosition;
			mikkInterface.m_getNormal = &MikkGetNormal;
			mikkInterface.m_getTexCoord = &MikkGetTexCoord;
			mikkInterface.m_setTSpaceBasic = &MikkSetTSpaceBasic;

			SMikkTSpaceContext context{};
			context.m_pInterface = &mikkInterface;
			context.m_pUserData = &gen;
			genTangSpaceDefault(&context); // 失敗(false)時は 0 のまま = 接線なしへ縮退
		}

		// 2) 新しい接線込みで再溶接する(BuildRenderMesh step 3 と同一条件 = 完全一致のみ併合)。
		//    index の個数と三角形順は不変なので submesh の firstIndex/indexCount はそのまま成立する。
		std::vector<StaticMeshVertex> weldedVertices{};
		weldedVertices.reserve(mesh.vertices.size());
		std::vector<uint32_t> newIndices(indexCount);
		std::unordered_map<StaticMeshVertex, uint32_t, StaticMeshVertexHash, StaticMeshVertexEqual> uniqueVertices{};
		uniqueVertices.reserve(indexCount);
		for (uint32_t i = 0; i < indexCount; ++i)
		{
			StaticMeshVertex vertex{};
			std::memcpy(vertex.position, &cornerPositions[static_cast<size_t>(i) * 3], sizeof(vertex.position));
			std::memcpy(vertex.normal, &cornerNormals[static_cast<size_t>(i) * 3], sizeof(vertex.normal));
			std::memcpy(vertex.uv, &cornerUvs[static_cast<size_t>(i) * 2], sizeof(vertex.uv));
			std::memcpy(vertex.tangent, &cornerTangents[static_cast<size_t>(i) * 4], sizeof(vertex.tangent));
			const auto [it, inserted]{
				uniqueVertices.try_emplace(vertex, static_cast<uint32_t>(weldedVertices.size())) };
			if (inserted)
			{
				weldedVertices.push_back(vertex);
			}
			newIndices[i] = it->second;
		}
		mesh.vertices = std::move(weldedVertices);
		mesh.indices = std::move(newIndices);
		// bounds は位置不変なのでそのまま。meshlet はこの後の BuildMeshlets が作り直す前提。
	}

	bool WriteMeshAssetFile(const char8_t* path, const Guid& assetGuid, const RenderMeshData& mesh)
	{
		// meta payload = product blob('ZPRB' + MeshProduct。AssetSystemV2 §5)。頂点/index/meshlet 本体は bulk。
		ProductBlobBuilder<MeshProduct> builder{};
		{
			MeshProduct& product{ builder.Root() };
			product.vertexCount = static_cast<uint32_t>(mesh.vertices.size());
			product.indexCount = static_cast<uint32_t>(mesh.indices.size());
			product.vertexStride = static_cast<uint32_t>(sizeof(StaticMeshVertex));
			product.boundsMin = mesh.boundsMin;
			product.boundsMax = mesh.boundsMax;
			product.subMeshes = builder.Append(
				Span<const StaticMeshSubMesh>{ mesh.subMeshes.data(), mesh.subMeshes.size() });
			product.meshletLods = builder.Append(
				Span<const StaticMeshMeshletLod>{ mesh.meshletLods.data(), mesh.meshletLods.size() });
			product.meshletCount = static_cast<uint32_t>(mesh.meshlets.size());
			product.meshletVertexCount = static_cast<uint32_t>(mesh.meshletVertices.size());
			product.meshletTriangleCount = static_cast<uint32_t>(mesh.meshletTriangles.size());
			product.meshletCullInfoCount = static_cast<uint32_t>(mesh.meshletCullInfo.size());
			product.vertexChunk = 0;
			product.indexChunk = 1;
			product.meshletChunk = 2;
			product.meshletVertexChunk = 3;
			product.meshletTriangleChunk = 4;
			product.meshletCullInfoChunk = 5;
			product.defaultMaterials = builder.Append(
				Span<const Guid>{ mesh.defaultMaterials.data(), mesh.defaultMaterials.size() });
			product.collisionHulls = builder.Append(
				Span<const CollisionHullRange>{ mesh.collisionHulls.data(), mesh.collisionHulls.size() });
			product.collisionHullPoints = builder.Append(
				Span<const CollisionHullPoint>{ mesh.collisionHullPoints.data(), mesh.collisionHullPoints.size() });
			product.collisionHullIndices = builder.Append(
				Span<const uint32_t>{ mesh.collisionHullIndices.data(), mesh.collisionHullIndices.size() });
			product.collisionFlags = mesh.collisionFlags;
			product.complexPositionCount = static_cast<uint32_t>(mesh.complexPositions.size());
			product.complexIndexCount = static_cast<uint32_t>(mesh.complexIndices.size());
			product.complexPositionChunk = 6;
			product.complexIndexChunk = 7;
			product.foliageVertexCount = static_cast<uint32_t>(mesh.foliageVertices.size());
			product.foliageChunk = 8;
		}
		const std::vector<std::byte> payloadBytes{ builder.Finish() };
		const Span<const std::byte> payload{ payloadBytes.data(), payloadBytes.size() };
		const Span<const std::byte> bulks[9]{
			{ reinterpret_cast<const std::byte*>(mesh.vertices.data()), mesh.vertices.size() * sizeof(StaticMeshVertex) },
			{ reinterpret_cast<const std::byte*>(mesh.indices.data()), mesh.indices.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(mesh.meshlets.data()), mesh.meshlets.size() * sizeof(StaticMeshMeshlet) },
			{ reinterpret_cast<const std::byte*>(mesh.meshletVertices.data()), mesh.meshletVertices.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(mesh.meshletTriangles.data()), mesh.meshletTriangles.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(mesh.meshletCullInfo.data()), mesh.meshletCullInfo.size() * sizeof(MeshletCullInfo) },
			{ reinterpret_cast<const std::byte*>(mesh.complexPositions.data()), mesh.complexPositions.size() * sizeof(CollisionHullPoint) },
			{ reinterpret_cast<const std::byte*>(mesh.complexIndices.data()), mesh.complexIndices.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(mesh.foliageVertices.data()), mesh.foliageVertices.size() * sizeof(FoliageVertexData) },
		};

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = kStaticMeshAssetTypeId;
		header.schemaVersion = ProductTraits<MeshProduct>::kVersion; // version スロット=ProductVersion(診断用)
		return SaveAssetFile(path, header, payload, Span<const Span<const std::byte>>{ bulks, 9 });
	}

	RenderMeshView RenderMeshData::View() const noexcept
	{
		RenderMeshView view{};
		view.vertices = Span<const StaticMeshVertex>{ vertices.data(), vertices.size() };
		view.indices = Span<const uint32_t>{ indices.data(), indices.size() };
		view.subMeshes = Span<const StaticMeshSubMesh>{ subMeshes.data(), subMeshes.size() };
		view.boundsMin = boundsMin;
		view.boundsMax = boundsMax;
		view.meshlets = Span<const StaticMeshMeshlet>{ meshlets.data(), meshlets.size() };
		view.meshletVertices = Span<const uint32_t>{ meshletVertices.data(), meshletVertices.size() };
		view.meshletTriangles = Span<const uint32_t>{ meshletTriangles.data(), meshletTriangles.size() };
		view.meshletLods = Span<const StaticMeshMeshletLod>{ meshletLods.data(), meshletLods.size() };
		view.meshletCullInfo = Span<const MeshletCullInfo>{ meshletCullInfo.data(), meshletCullInfo.size() };
		view.foliage = Span<const FoliageVertexData>{ foliageVertices.data(), foliageVertices.size() };
		view.defaultMaterials = Span<const Guid>{ defaultMaterials.data(), defaultMaterials.size() };
		view.collisionHulls = Span<const CollisionHullRange>{ collisionHulls.data(), collisionHulls.size() };
		view.collisionHullPoints =
			Span<const CollisionHullPoint>{ collisionHullPoints.data(), collisionHullPoints.size() };
		view.collisionHullIndices = Span<const uint32_t>{ collisionHullIndices.data(), collisionHullIndices.size() };
		view.collisionFlags = collisionFlags;
		view.complexPositions = Span<const CollisionHullPoint>{ complexPositions.data(), complexPositions.size() };
		view.complexIndices = Span<const uint32_t>{ complexIndices.data(), complexIndices.size() };
		return view;
	}

	void LoadedRenderMesh::EvictRenderBulk() noexcept
	{
		// レンダー CPU(頂点/index/meshlet 群)だけ解放する。payload(subMeshes/凸包/フラグ)と
		// complex コリジョン(bulk 6..7)は常駐のまま=物理/可視化/再バインドは動き続ける。
		view.vertices = {};
		view.indices = {};
		view.meshlets = {};
		view.meshletVertices = {};
		view.meshletTriangles = {};
		view.meshletCullInfo = {};
		view.foliage = {};
		bulk[8].clear();
		bulk[8].shrink_to_fit();
		for (size_t i{ 0 }; i < 6; ++i)
		{
			bulk[i].clear();
			bulk[i].shrink_to_fit();
		}
	}

	void BuildComplexCollision(RenderMeshData& mesh)
	{
		mesh.complexPositions.clear();
		mesh.complexIndices.clear();
		if (mesh.vertices.empty() || mesh.indices.empty())
		{
			return;
		}
		// 位置だけを weld(ビットパターン一致)して専用トライメッシュへ落とす。法線/UV 分割で
		// 複製された頂点が 1 点に潰れる=レンダー頂点よりだいぶ小さい(位置 12B・重複なし)。
		struct PositionKey final
		{
			uint32_t x, y, z;
			bool operator==(const PositionKey&) const noexcept = default;
		};
		struct PositionKeyHash final
		{
			size_t operator()(const PositionKey& key) const noexcept
			{
				return (static_cast<size_t>(key.x) * 0x9E3779B1u) ^ (static_cast<size_t>(key.y) * 0x85EBCA77u)
					^ (static_cast<size_t>(key.z) * 0xC2B2AE3Du);
			}
		};
		std::unordered_map<PositionKey, uint32_t, PositionKeyHash> weld{};
		weld.reserve(mesh.vertices.size());
		std::vector<uint32_t> remap(mesh.vertices.size());
		for (size_t v{ 0 }; v < mesh.vertices.size(); ++v)
		{
			PositionKey key{};
			std::memcpy(&key, mesh.vertices[v].position, sizeof(key));
			const auto [it, inserted]{ weld.emplace(key, static_cast<uint32_t>(mesh.complexPositions.size())) };
			if (inserted)
			{
				mesh.complexPositions.push_back(CollisionHullPoint{
					mesh.vertices[v].position[0], mesh.vertices[v].position[1], mesh.vertices[v].position[2] });
			}
			remap[v] = it->second;
		}
		mesh.complexIndices.reserve(mesh.indices.size());
		for (size_t i{ 0 }; i + 2 < mesh.indices.size(); i += 3)
		{
			const uint32_t i0{ remap[mesh.indices[i]] };
			const uint32_t i1{ remap[mesh.indices[i + 1]] };
			const uint32_t i2{ remap[mesh.indices[i + 2]] };
			if (i0 == i1 || i1 == i2 || i2 == i0)
			{
				continue; // weld で潰れた縮退三角形は物理に不要
			}
			mesh.complexIndices.push_back(i0);
			mesh.complexIndices.push_back(i1);
			mesh.complexIndices.push_back(i2);
		}
	}

	namespace
	{
		/** bulk チャンクのバイト列を読み、要素数ぶんの型付き span を開く(サイズ検証込み・コピー無し)。 */
		template<class T>
		[[nodiscard]] bool ReadBulkSpan(const char8_t* path, const AssetFileHeader& header,
			uint32_t chunkIndex, uint32_t count, std::vector<std::byte>& storage, Span<const T>& outSpan)
		{
			storage.clear();
			outSpan = {};
			if (count == 0)
			{
				return true;
			}
			if (chunkIndex >= header.bulkChunks.size()
				|| !ReadAssetBulkChunk(path, header.bulkChunks[chunkIndex], storage)
				|| storage.size() < static_cast<size_t>(count) * sizeof(T))
			{
				return false;
			}
			outSpan = Span<const T>{ reinterpret_cast<const T*>(storage.data()), count };
			return true;
		}
	}

	namespace
	{
		// 検証と view 構築の一本化(payloadBlob は outMesh が所有済み前提。読み・検証の真実はここ 1 本)。
		[[nodiscard]] bool OpenMeshPayload(
			const AssetFileHeader& header, const char8_t* path, LoadedRenderMesh& outMesh)
		{
			// version 不一致(レイアウト変更/旧形式)は Open 失敗 = 元ソース(FBX)からの再 import 対象。
			const std::optional<ProductView<MeshProduct>> blob{
				ProductView<MeshProduct>::Open(outMesh.payloadBlob.Bytes()) };
			if (!blob)
			{
				return false;
			}
			const MeshProduct& product{ blob->Root() };
			if (product.vertexStride != sizeof(StaticMeshVertex))
			{
				return false; // 頂点レイアウト契約が違う
			}
			RenderMeshView& view{ outMesh.view };
			view.boundsMin = product.boundsMin;
			view.boundsMax = product.boundsMax;

			// メタ span は payload blob 内を直接指す(payloadBlob は out が保持=view より長生き)。
			// 破損参照は空にせずロード失敗にする(fail-loud)。
			if (!ResolveInto(*blob, product.subMeshes, view.subMeshes)
				|| !ResolveInto(*blob, product.meshletLods, view.meshletLods)
				|| !ResolveInto(*blob, product.defaultMaterials, view.defaultMaterials)
				|| !ResolveInto(*blob, product.collisionHulls, view.collisionHulls)
				|| !ResolveInto(*blob, product.collisionHullPoints, view.collisionHullPoints)
				|| !ResolveInto(*blob, product.collisionHullIndices, view.collisionHullIndices))
			{
				return false;
			}
			view.collisionFlags = product.collisionFlags;

			if (!ReadBulkSpan(path, header, product.vertexChunk, product.vertexCount, outMesh.bulk[0], view.vertices)
				|| !ReadBulkSpan(path, header, product.indexChunk, product.indexCount, outMesh.bulk[1], view.indices))
			{
				return false;
			}
			// meshlet 群(空 = レガシー描画へフォールバック。cull info は DAG 無しなら空)。
			if (!ReadBulkSpan(path, header, product.meshletChunk, product.meshletCount, outMesh.bulk[2], view.meshlets)
				|| !ReadBulkSpan(path, header, product.meshletVertexChunk, product.meshletVertexCount, outMesh.bulk[3], view.meshletVertices)
				|| !ReadBulkSpan(path, header, product.meshletTriangleChunk, product.meshletTriangleCount, outMesh.bulk[4], view.meshletTriangles)
				|| !ReadBulkSpan(path, header, product.meshletCullInfoChunk, product.meshletCullInfoCount, outMesh.bulk[5], view.meshletCullInfo))
			{
				return false;
			}
			// complex コリジョン(UseComplexAsSimple のときだけ非空。evict 対象外の常駐チャンク)。
			if (!ReadBulkSpan(path, header, product.complexPositionChunk, product.complexPositionCount, outMesh.bulk[6], view.complexPositions)
				|| !ReadBulkSpan(path, header, product.complexIndexChunk, product.complexIndexCount, outMesh.bulk[7], view.complexIndices))
			{
				return false;
			}
			// 植生頂点ストリーム(集合体 cook のみ非空。頂点数と一致しないものは無視 = 風なし)。
			if (!ReadBulkSpan(path, header, product.foliageChunk, product.foliageVertexCount, outMesh.bulk[8], view.foliage))
			{
				return false;
			}
			if (view.foliage.size() != view.vertices.size())
			{
				view.foliage = {};
			}
			return true;
		}
	}

	bool ReadMeshAsset(
		const AssetFileHeader& header, ProductStorage&& payload, const char8_t* path,
		LoadedRenderMesh& outMesh)
	{
		outMesh = LoadedRenderMesh{};
		if (header.assetTypeId != kStaticMeshAssetTypeId)
		{
			return false;
		}
		// payload の所有権をそのまま引き取る(コピー無し。view はこの blob 内を直接指す)。
		outMesh.payloadBlob = std::move(payload);
		return OpenMeshPayload(header, path, outMesh);
	}

	bool ReadMeshAssetFile(const char8_t* path, LoadedRenderMesh& outMesh)
	{
		outMesh = LoadedRenderMesh{};
		std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
		if (!header || header->assetTypeId != kStaticMeshAssetTypeId)
		{
			return false;
		}
		if (!ReadAssetPayload(path, *header, outMesh.payloadBlob))
		{
			return false;
		}
		return OpenMeshPayload(*header, path, outMesh);
	}

	bool ReadMeshAssetFile(const char8_t* path, RenderMeshData& outMesh)
	{
		// view 読みの上のコピー実装(読み・検証の真実は 1 本に保つ)。cook/テスト/選別ツール用。
		LoadedRenderMesh loaded{};
		if (!ReadMeshAssetFile(path, loaded))
		{
			return false;
		}
		const RenderMeshView& view{ loaded.view };
		outMesh.vertices.assign(view.vertices.begin(), view.vertices.end());
		outMesh.indices.assign(view.indices.begin(), view.indices.end());
		outMesh.subMeshes.assign(view.subMeshes.begin(), view.subMeshes.end());
		outMesh.boundsMin = view.boundsMin;
		outMesh.boundsMax = view.boundsMax;
		outMesh.meshlets.assign(view.meshlets.begin(), view.meshlets.end());
		outMesh.meshletVertices.assign(view.meshletVertices.begin(), view.meshletVertices.end());
		outMesh.meshletTriangles.assign(view.meshletTriangles.begin(), view.meshletTriangles.end());
		outMesh.meshletLods.assign(view.meshletLods.begin(), view.meshletLods.end());
		outMesh.meshletCullInfo.assign(view.meshletCullInfo.begin(), view.meshletCullInfo.end());
		outMesh.defaultMaterials.assign(view.defaultMaterials.begin(), view.defaultMaterials.end());
		outMesh.collisionHulls.assign(view.collisionHulls.begin(), view.collisionHulls.end());
		outMesh.collisionHullPoints.assign(view.collisionHullPoints.begin(), view.collisionHullPoints.end());
		outMesh.collisionHullIndices.assign(view.collisionHullIndices.begin(), view.collisionHullIndices.end());
		outMesh.collisionFlags = view.collisionFlags;
		outMesh.complexPositions.assign(view.complexPositions.begin(), view.complexPositions.end());
		outMesh.complexIndices.assign(view.complexIndices.begin(), view.complexIndices.end());
		return true;
	}
}

// 静的リンクアンカー(ビルドシステムが /INCLUDE で参照する。詳細は ModuleBoilerplate.h)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_MODULE_BOILERPLATE(MeshCook)
