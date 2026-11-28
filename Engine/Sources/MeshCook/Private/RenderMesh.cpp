#include <ZnMeshCook/MeshStreamingLayout.h>
#include <ZnMeshCook/MeshVertexPack.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshCook.products.generated.h>
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshElements.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <mikktspace.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <string>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMeshCook, Info, All);

		// クラスタの slot の上限 = サブメッシュの slot の最大(空なら 0。MeshletMultiMaterialClusters.md F4)。
		[[nodiscard]] uint32_t MaxMaterialSlotOf(const Span<const StaticMeshSubMesh> subMeshes)
		{
			uint32_t maxSlot{ 0 };
			for (const StaticMeshSubMesh& subMesh : subMeshes)
			{
				maxSlot = std::max(maxSlot, subMesh.materialSlot);
			}
			return maxSlot;
		}
		// 溶接キー = 頂点 48B + 追加属性 12B(VertexColorUv1.md §2)。色や UV1 だけが違う角も別頂点のまま残る。
		// 追加属性を持たないメッシュは属性が全頂点で既定値 = 従来の 48B 比較と同じ結果。
		struct WeldKey final
		{
			StaticMeshVertex vertex{};
			StaticMeshVertexAttributes attributes{};
		};
		static_assert(sizeof(WeldKey) == sizeof(StaticMeshVertex) + sizeof(StaticMeshVertexAttributes), "パディング無し(バイト比較の前提)");

		// 完全一致(ビット等価)ハッシュ/比較。
		struct WeldKeyHash final
		{
			[[nodiscard]] size_t operator()(const WeldKey& key) const noexcept
			{
				const unsigned char* bytes{ reinterpret_cast<const unsigned char*>(&key) };
				size_t hash{ 1469598103934665603ull }; // FNV-1a
				for (size_t i = 0; i < sizeof(WeldKey); ++i)
				{
					hash ^= bytes[i];
					hash *= 1099511628211ull;
				}
				return hash;
			}
		};
		struct WeldKeyEqual final
		{
			[[nodiscard]] bool operator()(const WeldKey& a, const WeldKey& b) const noexcept
			{
				return std::memcmp(&a, &b, sizeof(WeldKey)) == 0;
			}
		};

		[[nodiscard]] uint8_t QuantizeUnorm8(const float value) noexcept
		{
			const float clamped{ value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value) };
			return static_cast<uint8_t>(clamped * 255.0f + 0.5f);
		}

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

	RenderMeshData BuildRenderMesh(const MeshDescriptor& mesh, std::vector<MeshValidationIssue>* outIssues,
		const RenderMeshBuildOptions& options)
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
		// 追加の頂点属性(options.vertexAttributes で要求されたものだけ。VertexColorUv1.md §2)。
		const bool wantColor0{ (options.vertexAttributes & kMeshVertexAttributeColor0) != 0 };
		const bool wantUv1{ (options.vertexAttributes & kMeshVertexAttributeUv1) != 0 };
		std::vector<StaticMeshVertexAttributes> cornerAttributes{};
		uint32_t attributeFlags{ 0 };
		if (wantColor0 || wantUv1)
		{
			cornerAttributes.reserve(cornerCount);
		}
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
				if (wantColor0 || wantUv1)
				{
					StaticMeshVertexAttributes attributes{};
					if (wantUv1 && mesh.HasFaceVertexTexCoord(faceVertex, 1))
					{
						const MeshTexCoord2f uv1{ mesh.GetFaceVertexTexCoord(faceVertex, 1) };
						attributes.uv1[0] = uv1.u;
						attributes.uv1[1] = uv1.v;
						attributeFlags |= kMeshVertexAttributeUv1;
					}
					if (wantColor0 && mesh.HasFaceVertexColor(faceVertex, 0))
					{
						const LinearColor& color{ mesh.GetFaceVertexColor(faceVertex, 0) };
						attributes.color0[0] = QuantizeUnorm8(color.GetR());
						attributes.color0[1] = QuantizeUnorm8(color.GetG());
						attributes.color0[2] = QuantizeUnorm8(color.GetB());
						attributes.color0[3] = QuantizeUnorm8(color.GetA());
						// 全角が白なら「持たない」と同じ(§2.1)。白以外が 1 つでもあれば持つ。
						if (attributes.color0[0] != 255 || attributes.color0[1] != 255 || attributes.color0[2] != 255
							|| attributes.color0[3] != 255)
						{
							attributeFlags |= kMeshVertexAttributeColor0;
						}
					}
					cornerAttributes.push_back(attributes);
				}
			}
		}
		if (attributeFlags == 0)
		{
			cornerAttributes.clear(); // どの属性も持たない = ストリームを作らない(従来とバイト単位で同じ)
		}
		else if ((attributeFlags & kMeshVertexAttributeUv1) == 0)
		{
			for (StaticMeshVertexAttributes& attributes : cornerAttributes)
			{
				attributes.uv1[0] = 0.0f; // 持たない属性の欄は既定値(溶接を余計に分けない)
				attributes.uv1[1] = 0.0f;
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
		std::unordered_map<WeldKey, uint32_t, WeldKeyHash, WeldKeyEqual> uniqueVertices{};
		uniqueVertices.reserve(cornerCount);
		const bool hasAttributes{ !cornerAttributes.empty() };

		for (uint32_t i = 0; i < cornerCount; ++i)
		{
			WeldKey key{};
			StaticMeshVertex& vertex{ key.vertex };
			std::memcpy(vertex.position, &cornerPositions[static_cast<size_t>(i) * 3], sizeof(vertex.position));
			std::memcpy(vertex.normal, &cornerNormals[static_cast<size_t>(i) * 3], sizeof(vertex.normal));
			std::memcpy(vertex.uv, &cornerUvs[static_cast<size_t>(i) * 2], sizeof(vertex.uv));
			std::memcpy(vertex.tangent, &cornerTangents[static_cast<size_t>(i) * 4], sizeof(vertex.tangent));
			if (hasAttributes)
			{
				key.attributes = cornerAttributes[i];
			}

			const auto [it, inserted]{ uniqueVertices.try_emplace(key, static_cast<uint32_t>(out.vertices.size())) };
			if (inserted)
			{
				out.vertices.push_back(vertex);
				if (hasAttributes)
				{
					out.vertexAttributes.push_back(key.attributes);
				}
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
		out.vertexAttributeFlags = hasAttributes ? attributeFlags : 0u;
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
		// 追加属性は頂点と同じ index で並ぶ(数が合わないものは壊れている = 書き出し時に弾かれる。ここでは捨てない)。
		const bool hasAttributes{ !mesh.vertexAttributes.empty() && mesh.vertexAttributes.size() == mesh.vertices.size() };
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
		std::vector<StaticMeshVertexAttributes> weldedAttributes{};
		if (hasAttributes)
		{
			weldedAttributes.reserve(mesh.vertices.size());
		}
		std::vector<uint32_t> newIndices(indexCount);
		std::unordered_map<WeldKey, uint32_t, WeldKeyHash, WeldKeyEqual> uniqueVertices{};
		uniqueVertices.reserve(indexCount);
		for (uint32_t i = 0; i < indexCount; ++i)
		{
			WeldKey key{};
			StaticMeshVertex& vertex{ key.vertex };
			std::memcpy(vertex.position, &cornerPositions[static_cast<size_t>(i) * 3], sizeof(vertex.position));
			std::memcpy(vertex.normal, &cornerNormals[static_cast<size_t>(i) * 3], sizeof(vertex.normal));
			std::memcpy(vertex.uv, &cornerUvs[static_cast<size_t>(i) * 2], sizeof(vertex.uv));
			std::memcpy(vertex.tangent, &cornerTangents[static_cast<size_t>(i) * 4], sizeof(vertex.tangent));
			if (hasAttributes)
			{
				key.attributes = mesh.vertexAttributes[mesh.indices[i]];
			}
			const auto [it, inserted]{
				uniqueVertices.try_emplace(key, static_cast<uint32_t>(weldedVertices.size())) };
			if (inserted)
			{
				weldedVertices.push_back(vertex);
				if (hasAttributes)
				{
					weldedAttributes.push_back(key.attributes);
				}
			}
			newIndices[i] = it->second;
		}
		mesh.vertices = std::move(weldedVertices);
		mesh.indices = std::move(newIndices);
		if (hasAttributes)
		{
			mesh.vertexAttributes = std::move(weldedAttributes);
		}
		// bounds は位置不変なのでそのまま。meshlet はこの後の BuildMeshlets が作り直す前提。
	}

	uint64_t ComputeCollisionHash(const RenderMeshData& mesh) noexcept
	{
		// FNV-1a 64bit。物理側で読まれる全データ(ハル表・点列・可視化 index・complex・フラグ・既定方針)を
		// 順に畳む。同一 cook 入力 = 同一値(決定的)。
		uint64_t hash{ 14695981039346656037ull };
		const auto feed{ [&hash](const void* bytes, size_t size) noexcept
		{
			const auto* p{ static_cast<const uint8_t*>(bytes) };
			for (size_t i{ 0 }; i < size; ++i)
			{
				hash ^= p[i];
				hash *= 1099511628211ull;
			}
		} };
		const auto feedCount{ [&feed](size_t count) noexcept
		{
			const uint64_t n{ static_cast<uint64_t>(count) };
			feed(&n, sizeof(n));
		} };
		feedCount(mesh.collisionHulls.size());
		feed(mesh.collisionHulls.data(), mesh.collisionHulls.size() * sizeof(CollisionHullRange));
		feedCount(mesh.collisionHullPoints.size());
		feed(mesh.collisionHullPoints.data(), mesh.collisionHullPoints.size() * sizeof(CollisionHullPoint));
		feedCount(mesh.collisionHullIndices.size());
		feed(mesh.collisionHullIndices.data(), mesh.collisionHullIndices.size() * sizeof(uint32_t));
		feedCount(mesh.complexPositions.size());
		feed(mesh.complexPositions.data(), mesh.complexPositions.size() * sizeof(CollisionHullPoint));
		feedCount(mesh.complexIndices.size());
		feed(mesh.complexIndices.data(), mesh.complexIndices.size() * sizeof(uint32_t));
		feed(&mesh.collisionFlags, sizeof(mesh.collisionFlags));
		feed(&mesh.collisionDefault, sizeof(mesh.collisionDefault));
		return hash;
	}

	namespace
	{
		/**
		* 1 つのサブメッシュ・1 つの UV セットの密度(ComputeSubMeshUvDensity の本体)。uvOf(頂点 index) が UV(float[2])を返す。
		* 面積を持つ三角形が無ければ 0(= 不明)。
		*/
		template <typename UvOf>
		[[nodiscard]] float ComputeUvSetDensity(const RenderMeshData& mesh, const StaticMeshSubMesh& subMesh, UvOf&& uvOf)
		{
			struct Sample final
			{
				float density{ 0.0f };
				float area{ 0.0f };
			};
			std::vector<Sample> samples{};
			double totalArea{ 0.0 };
			for (uint32_t triangle{ 0 }; triangle + 2 < subMesh.indexCount; triangle += 3)
			{
				const size_t base{ static_cast<size_t>(subMesh.firstIndex) + triangle };
				if (base + 2 >= mesh.indices.size())
				{
					break;
				}
				const uint32_t i0{ mesh.indices[base] };
				const uint32_t i1{ mesh.indices[base + 1] };
				const uint32_t i2{ mesh.indices[base + 2] };
				const StaticMeshVertex& v0{ mesh.vertices[i0] };
				const StaticMeshVertex& v1{ mesh.vertices[i1] };
				const StaticMeshVertex& v2{ mesh.vertices[i2] };
				const Vector3f p0{ v0.position[0], v0.position[1], v0.position[2] };
				const Vector3f e1{ Vector3f{ v1.position[0], v1.position[1], v1.position[2] } - p0 };
				const Vector3f e2{ Vector3f{ v2.position[0], v2.position[1], v2.position[2] } - p0 };
				const float worldArea{ 0.5f * Vector3f::Cross(e1, e2).Length() };
				const float* uv0{ uvOf(i0) };
				const float* uv1{ uvOf(i1) };
				const float* uv2{ uvOf(i2) };
				const float u1{ uv1[0] - uv0[0] };
				const float t1{ uv1[1] - uv0[1] };
				const float u2{ uv2[0] - uv0[0] };
				const float t2{ uv2[1] - uv0[1] };
				const float uvArea{ 0.5f * std::abs(u1 * t2 - t1 * u2) };
				if (!(worldArea > 1.0e-12f) || !(uvArea > 1.0e-14f))
				{
					continue; // 退化(面積 0 / UV が潰れている)は密度を持たない
				}
				samples.push_back(Sample{ .density = std::sqrt(uvArea / worldArea), .area = worldArea });
				totalArea += worldArea;
			}
			if (samples.empty())
			{
				return 0.0f;
			}
			// 面積で重み付けした 10 パーセンタイル(密度の低い側から面積を積み、全体の 10% に達したところ)。
			// 見積もりは密度で割る = 低密度の面ほど細かい mip が要る。低密度側を採るのが細かさ優先の安全側。
			std::sort(samples.begin(), samples.end(), [](const Sample& a, const Sample& b) { return a.density < b.density; });
			const double threshold{ totalArea * 0.1 };
			double accumulated{ 0.0 };
			float density{ samples.back().density };
			for (const Sample& sample : samples)
			{
				accumulated += sample.area;
				if (accumulated >= threshold)
				{
					density = sample.density;
					break;
				}
			}
			return density;
		}
	}

	float CombineUvSetDensities(const float uv0Density, const float uv1Density) noexcept
	{
		// 0 = 不明(ストリーマは直径の近似へ切り替える)。正の値を 0 で上書きしない(VertexColorUv1.md §2.5)。
		if (uv0Density > 0.0f && uv1Density > 0.0f)
		{
			return uv0Density < uv1Density ? uv0Density : uv1Density;
		}
		return uv0Density > 0.0f ? uv0Density : (uv1Density > 0.0f ? uv1Density : 0.0f);
	}

	std::vector<float> ComputeSubMeshUvDensity(const RenderMeshData& mesh)
	{
		// UV0 だけ。UV1 の密度は混ぜずに別に持つ(ComputeSubMeshUv1Density): どのテクスチャがどちらの UV で読まれるかは
		// マテリアルが知っている(MaterialProductTexture::uvSetMask)。混ぜると、UV1 がライトマップ用で潰れた面を持つメッシュで
		// UV0 で読むテクスチャまで最高解像度を要求する(2026-11-28 の実測。VertexColorUv1.md §2.5)。
		std::vector<float> densities(mesh.subMeshes.size(), 0.0f);
		for (size_t subMeshIndex{ 0 }; subMeshIndex < mesh.subMeshes.size(); ++subMeshIndex)
		{
			densities[subMeshIndex] = ComputeUvSetDensity(mesh, mesh.subMeshes[subMeshIndex],
				[&mesh](const uint32_t vertex) { return mesh.vertices[vertex].uv; });
		}
		return densities;
	}

	std::vector<float> ComputeSubMeshUv1Density(const RenderMeshData& mesh)
	{
		std::vector<float> densities(mesh.subMeshes.size(), 0.0f);
		const bool hasUv1{ (mesh.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0
			&& mesh.vertexAttributes.size() == mesh.vertices.size() };
		if (!hasUv1)
		{
			return densities;
		}
		for (size_t subMeshIndex{ 0 }; subMeshIndex < mesh.subMeshes.size(); ++subMeshIndex)
		{
			densities[subMeshIndex] = ComputeUvSetDensity(mesh, mesh.subMeshes[subMeshIndex],
				[&mesh](const uint32_t vertex) { return mesh.vertexAttributes[vertex].uv1; });
		}
		return densities;
	}

	std::vector<float> ComputeSubMeshBounds(const RenderMeshData& mesh)
	{
		constexpr float kLarge{ 3.0e38f };
		std::vector<float> bounds(mesh.subMeshes.size() * 6, 0.0f);
		for (size_t subMeshIndex{ 0 }; subMeshIndex < mesh.subMeshes.size(); ++subMeshIndex)
		{
			const StaticMeshSubMesh& subMesh{ mesh.subMeshes[subMeshIndex] };
			float* const box{ bounds.data() + subMeshIndex * 6 };
			box[0] = box[1] = box[2] = kLarge;
			box[3] = box[4] = box[5] = -kLarge;
			for (uint32_t offset{ 0 }; offset < subMesh.indexCount; ++offset)
			{
				const size_t at{ static_cast<size_t>(subMesh.firstIndex) + offset };
				if (at >= mesh.indices.size())
				{
					break;
				}
				const uint32_t vertex{ mesh.indices[at] };
				if (vertex >= mesh.vertices.size())
				{
					continue;
				}
				const float* const position{ mesh.vertices[vertex].position };
				for (int32_t axis{ 0 }; axis < 3; ++axis)
				{
					box[axis] = (std::min)(box[axis], position[axis]);
					box[3 + axis] = (std::max)(box[3 + axis], position[axis]);
				}
			}
		}
		return bounds;
	}

	namespace
	{
		// 箱の格子の 1 軸の復号(GPU の DecodeClusterBox と同じ式・同じ演算順)。
		[[nodiscard]] float DecodeOcclusionBoxCoord(const float center, const float radius, const uint32_t q) noexcept
		{
			return center + radius * (static_cast<float>(q) * (2.0f / 255.0f) - 1.0f);
		}
	}

	MeshletOcclusionBox BuildMeshletOcclusionBox(const float center[3], const float radius, const Span<const float> pointsXyz)
	{
		if (pointsXyz.empty() || (pointsXyz.size() % 3) != 0 || !std::isfinite(radius) || radius < 0.0f
			|| !std::isfinite(center[0]) || !std::isfinite(center[1]) || !std::isfinite(center[2]))
		{
			return kMeshletNoOcclusionBox;
		}
		uint32_t qMin[3]{};
		uint32_t qMax[3]{};
		for (uint32_t axis = 0; axis < 3; ++axis)
		{
			float lo{ std::numeric_limits<float>::infinity() };
			float hi{ -std::numeric_limits<float>::infinity() };
			for (size_t i = axis; i < pointsXyz.size(); i += 3)
			{
				if (!std::isfinite(pointsXyz[i]))
				{
					return kMeshletNoOcclusionBox;
				}
				lo = (std::min)(lo, pointsXyz[i]);
				hi = (std::max)(hi, pointsXyz[i]);
			}
			// 格子の位置の見積もり(double)→ 復号の式(float)で確かめて外へずらす。
			double tLo{ 0.0 };
			double tHi{ 255.0 };
			if (radius > 0.0f)
			{
				const double origin{ static_cast<double>(center[axis]) - static_cast<double>(radius) };
				const double scale{ 255.0 / (2.0 * static_cast<double>(radius)) };
				tLo = std::floor((static_cast<double>(lo) - origin) * scale);
				tHi = std::ceil((static_cast<double>(hi) - origin) * scale);
			}
			uint32_t a{ static_cast<uint32_t>(std::clamp(tLo, 0.0, 255.0)) };
			uint32_t b{ static_cast<uint32_t>(std::clamp(tHi, 0.0, 255.0)) };
			while (a > 0 && DecodeOcclusionBoxCoord(center[axis], radius, a) > lo)
			{
				--a;
			}
			while (b < 255 && DecodeOcclusionBoxCoord(center[axis], radius, b) < hi)
			{
				++b;
			}
			if (DecodeOcclusionBoxCoord(center[axis], radius, a) > lo || DecodeOcclusionBoxCoord(center[axis], radius, b) < hi || a > b)
			{
				return kMeshletNoOcclusionBox; // 球の格子で包めない(点が球の外)
			}
			qMin[axis] = a;
			qMax[axis] = b;
		}
		return MeshletOcclusionBox{ qMin[0] | (qMin[1] << 8) | (qMin[2] << 16) | (qMax[0] << 24), qMax[1] | (qMax[2] << 8) };
	}

	bool DecodeMeshletOcclusionBox(const float center[3], const float radius, const MeshletOcclusionBox& box, float outMin[3], float outMax[3])
	{
		const uint32_t qMin[3]{ box.minXyzMaxX & 0xFFu, (box.minXyzMaxX >> 8) & 0xFFu, (box.minXyzMaxX >> 16) & 0xFFu };
		const uint32_t qMax[3]{ box.minXyzMaxX >> 24, box.maxYz & 0xFFu, (box.maxYz >> 8) & 0xFFu };
		if (qMin[0] > qMax[0])
		{
			return false;
		}
		for (uint32_t axis = 0; axis < 3; ++axis)
		{
			outMin[axis] = DecodeOcclusionBoxCoord(center[axis], radius, qMin[axis]);
			outMax[axis] = DecodeOcclusionBoxCoord(center[axis], radius, qMax[axis]);
		}
		return true;
	}

	namespace
	{
		template <typename T>
		[[nodiscard]] Span<const std::byte> BytesOf(const std::vector<T>& values) noexcept
		{
			return Span<const std::byte>{ reinterpret_cast<const std::byte*>(values.data()), values.size() * sizeof(T) };
		}

		/**
		* ページ化メッシュの書き出し(MeshStreaming.md §4.7)。LOD0 の頂点/index/メッシュレット群は持たず、根ブロック・代用形状・
		* ページ本体を持つ。bulk は全部 CAS(内容アドレス = 再 cook しても読みかけの世代のページは変わらない)。
		*/
		[[nodiscard]] bool WritePagedMeshAssetFile(const char8_t* path, const Guid& assetGuid, const RenderMeshData& mesh,
			const MeshStreamingLayout& layout, std::string* outError)
		{
			// 階層カリングの木: クラスタは根 → ページ順に振り直されるので、メンバーを新しい番号へ(MeshletHierarchyCull.md §2.1)。
			std::vector<uint32_t> hierarchy{ mesh.meshletHierarchy };
			if (!hierarchy.empty())
			{
				std::vector<uint32_t> newIndexOfOld(layout.sourceClusterOf.size(), 0xFFFFFFFFu);
				for (uint32_t n = 0; n < static_cast<uint32_t>(layout.sourceClusterOf.size()); ++n)
				{
					if (layout.sourceClusterOf[n] < newIndexOfOld.size())
					{
						newIndexOfOld[layout.sourceClusterOf[n]] = n;
					}
				}
				RemapMeshletHierarchyMembers(hierarchy, Span<const uint32_t>{ newIndexOfOld.data(), newIndexOfOld.size() });
				const char* reason{ nullptr };
				if (!ValidateMeshletHierarchy(Span<const uint32_t>{ hierarchy.data(), hierarchy.size() }, layout.clusterCount, &reason))
				{
					// 崩れた木を黙って消すと cook の不具合が表に出ない = 書かずに失敗する。
					if (outError != nullptr)
					{
						*outError = std::string{ "ページ化の振り直し後の階層カリングの木が壊れている: " } + reason;
					}
					return false;
				}
			}
			ProductBlobBuilder<MeshProduct> builder{};
			{
				MeshProduct& product{ builder.Root() };
				product.vertexStride = static_cast<uint32_t>(sizeof(StaticMeshVertex));
				product.boundsMin = mesh.boundsMin;
				product.boundsMax = mesh.boundsMax;
				product.subMeshes = builder.Append(Span<const StaticMeshSubMesh>{ mesh.subMeshes.data(), mesh.subMeshes.size() });
				const std::vector<float> uvDensity{ ComputeSubMeshUvDensity(mesh) };
				product.subMeshUvDensity = builder.Append(Span<const float>{ uvDensity.data(), uvDensity.size() });
				const std::vector<float> uv1Density{ ComputeSubMeshUv1Density(mesh) };
				product.subMeshUv1Density = builder.Append(Span<const float>{ uv1Density.data(), uv1Density.size() });
				const std::vector<float> subMeshBounds{ ComputeSubMeshBounds(mesh) };
				product.subMeshBounds = builder.Append(Span<const float>{ subMeshBounds.data(), subMeshBounds.size() });
				product.vertexChunk = mesh_bulk::kVertices;
				product.indexChunk = mesh_bulk::kIndices;
				product.meshletChunk = mesh_bulk::kMeshlets;
				product.meshletVertexChunk = mesh_bulk::kMeshletVertices;
				product.meshletTriangleChunk = mesh_bulk::kMeshletTriangles;
				product.meshletCullInfoChunk = mesh_bulk::kMeshletCullInfo;
				product.defaultMaterials = builder.Append(Span<const Guid>{ mesh.defaultMaterials.data(), mesh.defaultMaterials.size() });
				product.collisionHulls = builder.Append(Span<const CollisionHullRange>{ mesh.collisionHulls.data(), mesh.collisionHulls.size() });
				product.collisionHullIndices = builder.Append(Span<const uint32_t>{ mesh.collisionHullIndices.data(), mesh.collisionHullIndices.size() });
				product.collisionFlags = mesh.collisionFlags;
				product.complexPositionCount = static_cast<uint32_t>(mesh.complexPositions.size());
				product.complexIndexCount = static_cast<uint32_t>(mesh.complexIndices.size());
				product.complexPositionChunk = mesh_bulk::kComplexPositions;
				product.complexIndexChunk = mesh_bulk::kComplexIndices;
				product.foliageChunk = mesh_bulk::kFoliage;
				product.collisionDefault = mesh.collisionDefault;
				product.collisionHullPointCount = static_cast<uint32_t>(mesh.collisionHullPoints.size());
				product.collisionHullPointChunk = mesh_bulk::kCollisionHullPoints;
				product.collisionHash = ComputeCollisionHash(mesh);
				product.productFlags = kMeshProductFlagPaged;

				product.streamingPages = builder.Append(Span<const MeshStreamingPage>{ layout.pages.data(), layout.pages.size() });
				product.streamingDependencies = builder.Append(Span<const uint32_t>{ layout.dependencies.data(), layout.dependencies.size() });
				product.streamingFallbackRanges = builder.Append(
					Span<const StaticMeshSubMesh>{ layout.fallbackRanges.data(), layout.fallbackRanges.size() });
				product.streamingRoot = layout.root;
				product.streamingClusterCount = layout.clusterCount;
				product.streamingRootClusterCount = layout.rootClusterCount;
				product.streamingFallbackVertexCount = layout.fallbackVertexCount;
				product.streamingFallbackIndexCount = static_cast<uint32_t>(layout.fallbackIndices.size());
				product.streamingPositionBias = Vector3f{ layout.positionBias[0], layout.positionBias[1], layout.positionBias[2] };
				product.streamingPositionStep = layout.positionStep;
				product.streamingRootChunk = mesh_bulk::kStreamingRoot;
				product.streamingFallbackIndexChunk = mesh_bulk::kStreamingFallbackIndices;
				product.streamingPageChunk = mesh_bulk::kStreamingPages;
				product.streamingLod0VertexCount = static_cast<uint32_t>(mesh.vertices.size());
				product.streamingLod0TriangleCount = static_cast<uint32_t>(mesh.indices.size() / 3);
				product.meshletHierarchyWordCount = static_cast<uint32_t>(hierarchy.size());
				product.meshletHierarchyChunk = mesh_bulk::kMeshletHierarchy;
			}
			const std::vector<std::byte> payloadBytes{ builder.Finish() };

			Span<const std::byte> bulks[mesh_bulk::kCount]{};
			bulks[mesh_bulk::kComplexPositions] = BytesOf(mesh.complexPositions);
			bulks[mesh_bulk::kComplexIndices] = BytesOf(mesh.complexIndices);
			bulks[mesh_bulk::kCollisionHullPoints] = BytesOf(mesh.collisionHullPoints);
			bulks[mesh_bulk::kStreamingRoot] = BytesOf(layout.rootBlock);
			bulks[mesh_bulk::kStreamingFallbackIndices] = BytesOf(layout.fallbackIndices);
			bulks[mesh_bulk::kStreamingPages] = BytesOf(layout.pageData);
			bulks[mesh_bulk::kMeshletHierarchy] = BytesOf(hierarchy);

			AssetFileHeader header{};
			header.assetGuid = assetGuid;
			header.assetTypeId = AssetTypeIds::kStaticMesh;
			header.schemaVersion = ProductTraits<MeshProduct>::kVersion;
			header.bulkChunks.resize(mesh_bulk::kCount);
			for (uint32_t row = 0; row < mesh_bulk::kCount; ++row)
			{
				if (!StoreAssetCasChunk(path, bulks[row], header.bulkChunks[row]))
				{
					return false;
				}
			}
			return SaveAssetFileWithChunkRefs(path, header, Span<const std::byte>{ payloadBytes.data(), payloadBytes.size() });
		}
	}

	bool WriteMeshAssetFile(const char8_t* path, const Guid& assetGuid, const RenderMeshData& mesh,
		const MeshWriteOptions& options)
	{
		// meta payload = product blob('ZPRB' + MeshProduct。AssetSystemV2 §5)。頂点/index/meshlet 本体は bulk。
		// strip(Server profile): 描画 bulk を空で焼く(bounds/subMeshes/既定マテリアル/物理は残す)。
		const bool strip{ options.stripRenderData };
		// 追加の頂点属性は vertices と同じ数・flags と空/非空が一致すること(崩れた製品を書かない)。
		if (!mesh.vertexAttributes.empty() && (mesh.vertexAttributes.size() != mesh.vertices.size()
			|| mesh.vertexAttributeFlags == 0 || (mesh.vertexAttributeFlags & ~kMeshVertexAttributeAll) != 0))
		{
			if (options.outError != nullptr)
			{
				*options.outError = "vertexAttributes の数か flags が頂点と合わない";
			}
			return false;
		}
		// ページ化(MeshStreaming.md §4.1。条件に合わなければ従来の形式)。前提が崩れたら書かずに失敗する。
		if (!strip && options.enableStreaming)
		{
			MeshStreamingLayout layout{};
			MeshStreamingBuildOptions streamingOptions{};
			streamingOptions.rootBudgetBytes = options.streamingRootBudgetBytes;
			if (!BuildMeshStreamingLayout(mesh, streamingOptions, layout, options.outError))
			{
				return false;
			}
			if (layout.paged)
			{
				return WritePagedMeshAssetFile(path, assetGuid, mesh, layout, options.outError);
			}
		}
		// MeshVertexCompression.md 段 A: 頂点を GPU に置く形で書く(実行時の GPU 化と同じ関数 = 同じバイト列)。
		const bool packVertices{ !strip && options.packVertexStream && !mesh.vertices.empty() };
		std::vector<std::byte> packedVertexStream{};
		if (packVertices)
		{
			MeshVertexQuantization quant{};
			bool hasFoliage{ false };
			BuildPackedMeshVertexStream(mesh.View(), packedVertexStream, quant, hasFoliage);
		}
		ProductBlobBuilder<MeshProduct> builder{};
		{
			MeshProduct& product{ builder.Root() };
			product.vertexCount = strip ? 0u : static_cast<uint32_t>(mesh.vertices.size());
			product.indexCount = strip ? 0u : static_cast<uint32_t>(mesh.indices.size());
			product.vertexStride = static_cast<uint32_t>(sizeof(StaticMeshVertex));
			product.boundsMin = mesh.boundsMin;
			product.boundsMax = mesh.boundsMax;
			product.subMeshes = builder.Append(
				Span<const StaticMeshSubMesh>{ mesh.subMeshes.data(), mesh.subMeshes.size() });
			// テクスチャストリーミングの見積もり用(strip = 描画しないので不要)。
			const std::vector<float> uvDensity{ strip ? std::vector<float>{} : ComputeSubMeshUvDensity(mesh) };
			product.subMeshUvDensity = builder.Append(Span<const float>{ uvDensity.data(), uvDensity.size() });
			const std::vector<float> uv1Density{ strip ? std::vector<float>{} : ComputeSubMeshUv1Density(mesh) };
			product.subMeshUv1Density = builder.Append(Span<const float>{ uv1Density.data(), uv1Density.size() });
			const std::vector<float> subMeshBounds{ strip ? std::vector<float>{} : ComputeSubMeshBounds(mesh) };
			product.subMeshBounds = builder.Append(Span<const float>{ subMeshBounds.data(), subMeshBounds.size() });
			product.meshletLods = builder.Append(strip
				? Span<const StaticMeshMeshletLod>{}
				: Span<const StaticMeshMeshletLod>{ mesh.meshletLods.data(), mesh.meshletLods.size() });
			product.meshletCount = strip ? 0u : static_cast<uint32_t>(mesh.meshlets.size());
			product.meshletVertexCount = strip ? 0u : static_cast<uint32_t>(mesh.meshletVertices.size());
			product.meshletTriangleCount = strip ? 0u : static_cast<uint32_t>(mesh.meshletTriangles.size());
			product.meshletCullInfoCount = strip ? 0u : static_cast<uint32_t>(mesh.meshletCullInfo.size());
			product.vertexChunk = mesh_bulk::kVertices;
			product.indexChunk = mesh_bulk::kIndices;
			product.meshletChunk = mesh_bulk::kMeshlets;
			product.meshletVertexChunk = mesh_bulk::kMeshletVertices;
			product.meshletTriangleChunk = mesh_bulk::kMeshletTriangles;
			product.meshletCullInfoChunk = mesh_bulk::kMeshletCullInfo;
			product.defaultMaterials = builder.Append(
				Span<const Guid>{ mesh.defaultMaterials.data(), mesh.defaultMaterials.size() });
			product.collisionHulls = builder.Append(
				Span<const CollisionHullRange>{ mesh.collisionHulls.data(), mesh.collisionHulls.size() });
			product.collisionHullIndices = builder.Append(
				Span<const uint32_t>{ mesh.collisionHullIndices.data(), mesh.collisionHullIndices.size() });
			product.collisionFlags = mesh.collisionFlags;
			product.complexPositionCount = static_cast<uint32_t>(mesh.complexPositions.size());
			product.complexIndexCount = static_cast<uint32_t>(mesh.complexIndices.size());
			product.complexPositionChunk = mesh_bulk::kComplexPositions;
			product.complexIndexChunk = mesh_bulk::kComplexIndices;
			product.foliageVertexCount = strip ? 0u : static_cast<uint32_t>(mesh.foliageVertices.size());
			product.foliageChunk = mesh_bulk::kFoliage;
			product.vertexAttributeCount = strip ? 0u : static_cast<uint32_t>(mesh.vertexAttributes.size());
			product.vertexAttributeChunk = mesh_bulk::kVertexAttributes;
			product.vertexAttributeFlags = strip || mesh.vertexAttributes.empty() ? 0u : mesh.vertexAttributeFlags;
			product.meshletHierarchyWordCount = strip ? 0u : static_cast<uint32_t>(mesh.meshletHierarchy.size());
			product.meshletHierarchyChunk = mesh_bulk::kMeshletHierarchy;
			product.collisionDefault = mesh.collisionDefault;
			product.collisionHullPointCount = static_cast<uint32_t>(mesh.collisionHullPoints.size());
			product.collisionHullPointChunk = mesh_bulk::kCollisionHullPoints;
			product.collisionHash = ComputeCollisionHash(mesh);
			product.productFlags = strip ? kMeshProductFlagNoRenderData : 0u;
			if (packVertices)
			{
				// MeshVertexCompression.md 段 A: 頂点の bulk = GPU に置く形。植生・追加属性はその中(数と flags は product に残す)。
				product.vertexStride = kPackedMeshVertexStride;
				product.productFlags |= kMeshProductFlagPackedVertexStream;
			}
		}
		const std::vector<std::byte> payloadBytes{ builder.Finish() };
		const Span<const std::byte> payload{ payloadBytes.data(), payloadBytes.size() };
		const auto renderBytes{ [strip](const void* data, size_t size) noexcept
		{
			return strip ? Span<const std::byte>{} : Span<const std::byte>{ static_cast<const std::byte*>(data), size };
		} };
		Span<const std::byte> bulks[mesh_bulk::kCount]{};
		bulks[mesh_bulk::kVertices] = packVertices
			? Span<const std::byte>{ packedVertexStream.data(), packedVertexStream.size() }
			: renderBytes(mesh.vertices.data(), mesh.vertices.size() * sizeof(StaticMeshVertex));
		bulks[mesh_bulk::kIndices] = renderBytes(mesh.indices.data(), mesh.indices.size() * sizeof(uint32_t));
		bulks[mesh_bulk::kMeshlets] = renderBytes(mesh.meshlets.data(), mesh.meshlets.size() * sizeof(StaticMeshMeshlet));
		bulks[mesh_bulk::kMeshletVertices] = renderBytes(mesh.meshletVertices.data(), mesh.meshletVertices.size() * sizeof(uint32_t));
		bulks[mesh_bulk::kMeshletTriangles] = renderBytes(mesh.meshletTriangles.data(), mesh.meshletTriangles.size() * sizeof(uint32_t));
		bulks[mesh_bulk::kMeshletCullInfo] = renderBytes(mesh.meshletCullInfo.data(), mesh.meshletCullInfo.size() * sizeof(MeshletCullInfo));
		bulks[mesh_bulk::kComplexPositions] = { reinterpret_cast<const std::byte*>(mesh.complexPositions.data()), mesh.complexPositions.size() * sizeof(CollisionHullPoint) };
		bulks[mesh_bulk::kComplexIndices] = { reinterpret_cast<const std::byte*>(mesh.complexIndices.data()), mesh.complexIndices.size() * sizeof(uint32_t) };
		if (!packVertices) // 詰めた形では植生・追加属性は頂点の bulk の中
		{
			bulks[mesh_bulk::kFoliage] = renderBytes(mesh.foliageVertices.data(), mesh.foliageVertices.size() * sizeof(FoliageVertexData));
			bulks[mesh_bulk::kVertexAttributes] = renderBytes(
				mesh.vertexAttributes.data(), mesh.vertexAttributes.size() * sizeof(StaticMeshVertexAttributes));
		}
		bulks[mesh_bulk::kMeshletHierarchy] = renderBytes(mesh.meshletHierarchy.data(), mesh.meshletHierarchy.size() * sizeof(uint32_t));
		// クラスタの遮蔽の箱(メッシュレットと同数のときだけ。数の合わない箱は書かない = 箱なし)。
		if (mesh.meshletBoxes.size() == mesh.meshlets.size())
		{
			bulks[mesh_bulk::kMeshletBoxes] = renderBytes(mesh.meshletBoxes.data(), mesh.meshletBoxes.size() * sizeof(MeshletOcclusionBox));
		}
		bulks[mesh_bulk::kCollisionHullPoints] = { reinterpret_cast<const std::byte*>(mesh.collisionHullPoints.data()), mesh.collisionHullPoints.size() * sizeof(CollisionHullPoint) };

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = AssetTypeIds::kStaticMesh;
		header.schemaVersion = ProductTraits<MeshProduct>::kVersion; // version スロット=ProductVersion(診断用)
		return SaveAssetFile(path, header, payload, Span<const Span<const std::byte>>{ bulks, mesh_bulk::kCount });
	}

	MeshletMaterialTable BuildMeshletMaterialTable(const std::vector<uint32_t>& triangles, const std::vector<uint32_t>& triangleSlots)
	{
		ZEN_ASSERT(triangles.size() == triangleSlots.size() * 3);
		std::vector<uint32_t> order(triangleSlots.size());
		for (uint32_t t = 0; t < static_cast<uint32_t>(order.size()); ++t)
		{
			order[t] = t;
		}
		std::stable_sort(order.begin(), order.end(), [&](const uint32_t a, const uint32_t b) { return triangleSlots[a] < triangleSlots[b]; });
		MeshletMaterialTable table{};
		table.triangles.reserve(triangles.size());
		table.triangleSlots.reserve(triangleSlots.size());
		for (const uint32_t t : order)
		{
			table.triangles.insert(table.triangles.end(), { triangles[t * 3u], triangles[t * 3u + 1], triangles[t * 3u + 2] });
			const uint32_t slot{ triangleSlots[t] };
			table.triangleSlots.push_back(slot);
			if (table.ranges.empty() || table.ranges.back().slot != slot)
			{
				table.ranges.push_back(MeshletMaterialRange{ slot, static_cast<uint32_t>(table.triangleSlots.size() - 1), 0 });
			}
			++table.ranges.back().triangleCount;
		}
		return table;
	}

	MeshletTriangleIdentityIndex::MeshletTriangleIdentityIndex(const std::vector<uint32_t>& indices)
	{
		_entries.reserve(indices.size() / 3);
		for (uint32_t t = 0; t < static_cast<uint32_t>(indices.size() / 3); ++t)
		{
			_entries.push_back(Entry{ indices[t * 3u], indices[t * 3u + 1], indices[t * 3u + 2], t });
		}
		std::sort(_entries.begin(), _entries.end(), [](const Entry& x, const Entry& y)
		{
			if (x.a != y.a) { return x.a < y.a; }
			if (x.b != y.b) { return x.b < y.b; }
			if (x.c != y.c) { return x.c < y.c; }
			return x.triangle < y.triangle;
		});
		_taken.assign(_entries.size(), 0);
		_remaining = _entries.size();
	}

	uint32_t MeshletTriangleIdentityIndex::TakeExact(const uint32_t a, const uint32_t b, const uint32_t c)
	{
		const Entry key{ a, b, c, 0 };
		auto it{ std::lower_bound(_entries.begin(), _entries.end(), key, [](const Entry& x, const Entry& y)
		{
			if (x.a != y.a) { return x.a < y.a; }
			if (x.b != y.b) { return x.b < y.b; }
			return x.c < y.c;
		}) };
		for (; it != _entries.end() && it->a == a && it->b == b && it->c == c; ++it)
		{
			const size_t position{ static_cast<size_t>(it - _entries.begin()) };
			if (_taken[position] == 0)
			{
				_taken[position] = 1;
				--_remaining;
				return it->triangle;
			}
		}
		return UINT32_MAX;
	}

	uint32_t MeshletTriangleIdentityIndex::Take(const uint32_t a, const uint32_t b, const uint32_t c)
	{
		uint32_t found{ TakeExact(a, b, c) };
		if (found == UINT32_MAX)
		{
			found = TakeExact(b, c, a);
		}
		if (found == UINT32_MAX)
		{
			found = TakeExact(c, a, b);
		}
		return found;
	}

	bool ValidateMeshletMaterialTables(const Span<const StaticMeshMeshlet> headers, const Span<const uint32_t> triangleWords,
		const uint32_t triangleOffsetBase, const uint32_t maxSlot, std::string* const outError)
	{
		const auto fail = [&](const size_t cluster, const char* const reason)
		{
			if (outError != nullptr)
			{
				*outError = "クラスタ " + std::to_string(cluster) + " の材質: " + reason;
			}
			return false;
		};
		for (size_t c = 0; c < headers.size(); ++c)
		{
			const StaticMeshMeshlet& header{ headers[c] };
			const uint32_t triangleCount{ (header.counts >> 8) & 0xFFu };
			if (!MeshletIsMultiMaterial(header))
			{
				if (MeshletSingleMaterialSlot(header) > maxSlot)
				{
					return fail(c, "slot がサブメッシュの slot の最大を超える");
				}
				continue;
			}
			const uint32_t rangeCount{ MeshletMaterialTableWords(header) };
			if (rangeCount < 2 || rangeCount > kMeshletMaxMaterialRanges)
			{
				return fail(c, "範囲数が 2..64 の外");
			}
			if (header.triangleOffset < triangleOffsetBase
				|| uint64_t{ header.triangleOffset - triangleOffsetBase } + triangleCount + rangeCount > triangleWords.size())
			{
				return fail(c, "範囲表が三角形区画の外");
			}
			const uint32_t tableBegin{ header.triangleOffset - triangleOffsetBase + triangleCount };
			uint32_t next{ 0 };
			for (uint32_t r = 0; r < rangeCount; ++r)
			{
				const MeshletMaterialRange range{ UnpackMeshletMaterialRange(triangleWords[tableBegin + r]) };
				if (range.slot > maxSlot)
				{
					return fail(c, "範囲の slot がサブメッシュの slot の最大を超える");
				}
				if (r > 0 && range.slot <= UnpackMeshletMaterialRange(triangleWords[tableBegin + r - 1]).slot)
				{
					return fail(c, "範囲の slot が昇順でない(重複を含む)");
				}
				if (range.firstTriangle != next || range.triangleCount == 0)
				{
					return fail(c, "範囲が連続でない / 空の範囲");
				}
				next += range.triangleCount;
			}
			if (next != triangleCount)
			{
				return fail(c, "範囲の三角形数の和がクラスタの三角形数と違う");
			}
		}
		return true;
	}

	bool ValidateMeshletHierarchy(const Span<const uint32_t> words, const uint32_t clusterCount, const char** outReason,
		const Span<const MeshletCullInfo> cullInfo, const Span<const StaticMeshMeshlet> meshlets)
	{
		const auto fail = [outReason](const char* reason)
		{
			if (outReason != nullptr)
			{
				*outReason = reason;
			}
			return false;
		};
		using namespace meshlet_hierarchy;
		if (words.size() < kHeaderWords)
		{
			return fail("ヘッダが無い");
		}
		const uint32_t levelCount{ words[0] };
		const uint32_t nodeCount{ words[1] };
		const uint32_t memberCount{ words[2] };
		const uint64_t nodesOffset{ NodesWordOffset(levelCount) };
		if (words[3] != kFormatVersion)
		{
			return fail("形式の版が違う(古い cook)");
		}
		if (levelCount == 0 || nodeCount == 0 || levelCount > nodeCount
			|| nodesOffset + uint64_t{ nodeCount } * kNodeWords + memberCount != words.size())
		{
			return fail("大きさが合わない");
		}
		if (levelCount > kMaxTrees)
		{
			return fail("木の数が上限を超える(走査のシェーダが扱えない)");
		}
		if (memberCount != clusterCount)
		{
			return fail("メンバー数がクラスタ数と違う");
		}
		const auto* nodes{ reinterpret_cast<const MeshletHierarchyNode*>(words.data() + nodesOffset) };
		const uint32_t* members{ words.data() + nodesOffset + uint64_t{ nodeCount } * kNodeWords };
		std::vector<uint8_t> seen(clusterCount, 0);
		for (uint32_t level = 0; level < levelCount; ++level)
		{
			const uint32_t begin{ words[kHeaderWords + level] };
			const uint32_t end{ words[kHeaderWords + level + 1] };
			if (begin >= end || end > nodeCount || (level == 0 && begin != 0))
			{
				return fail("段の木の範囲が合わない");
			}
		}
		if (words[kHeaderWords + levelCount] != nodeCount)
		{
			return fail("段の表の最後がノード数でない");
		}
		if (!cullInfo.empty() && cullInfo.size() != clusterCount)
		{
			return fail("カリング情報の数がクラスタ数と違う");
		}
		if (!meshlets.empty() && meshlets.size() != clusterCount)
		{
			return fail("クラスタの数が合わない");
		}
		// 子は自分より後ろに連続し、どのノードの親もちょうど 1 つ(木の根は段の表のもの)。深さ(根 = 0)は段ごとの走査の段数になる
		// (MeshletHierarchyCull.md §8.1)= 幅優先で親から伝える。
		{
			std::vector<uint32_t> parentCount(nodeCount, 0u);
			std::vector<uint32_t> depth(nodeCount, 0u);
			for (uint32_t i = 0; i < nodeCount; ++i)
			{
				const MeshletHierarchyNode& node{ nodes[i] };
				if (node.childCount == 0)
				{
					continue;
				}
				if (node.firstChild <= i || uint64_t{ node.firstChild } + node.childCount > nodeCount)
				{
					return fail("子の範囲が前へ進まない・範囲外");
				}
				if (node.childCount > kMaxChildren)
				{
					return fail("子の数が上限(段のカーネルのレーン数)を超える");
				}
				for (uint32_t c = node.firstChild; c < node.firstChild + node.childCount; ++c)
				{
					if (parentCount[c]++ != 0)
					{
						return fail("親が 2 つあるノード");
					}
					depth[c] = depth[i] + 1;
					if (depth[c] > kMaxDepth)
					{
						return fail("木が深すぎる(段ごとの走査の段数の上限)");
					}
				}
			}
			for (uint32_t level = 0; level < levelCount; ++level)
			{
				if (parentCount[words[kHeaderWords + level]] != 0)
				{
					return fail("段の木の根に親がある");
				}
			}
			for (uint32_t i = 0; i < nodeCount; ++i)
			{
				bool isRoot{ false };
				for (uint32_t level = 0; level < levelCount && !isRoot; ++level)
				{
					isRoot = words[kHeaderWords + level] == i;
				}
				if (!isRoot && parentCount[i] == 0)
				{
					return fail("親の無いノード(根でない)");
				}
			}
		}
		for (uint32_t i = 0; i < nodeCount; ++i)
		{
			const MeshletHierarchyNode& node{ nodes[i] };
			if (!(node.radius >= 0.0f) || !(node.maxParentError >= 0.0f) || !(node.minSelfError >= 0.0f))
			{
				return fail("ノードの球・誤差が不正");
			}
			if (node.memberCount > 0)
			{
				if (node.childCount != 0 || uint64_t{ node.memberOffset } + node.memberCount > memberCount)
				{
					return fail("葉が不正");
				}
				for (uint32_t k = 0; k < node.memberCount; ++k)
				{
					const uint32_t cluster{ members[node.memberOffset + k] };
					if (cluster >= clusterCount || seen[cluster] != 0)
					{
						return fail("メンバーが範囲外か重複");
					}
					seen[cluster] = 1;
					if (!meshlets.empty())
					{
						// 形式の版 3: 葉の球は描画の球も包む(ノード単位の視錐台・寄与の刈り込みの前提。§8.1)。
						const StaticMeshMeshlet& m{ meshlets[cluster] };
						const double bx{ static_cast<double>(m.center[0]) - node.center[0] };
						const double by{ static_cast<double>(m.center[1]) - node.center[1] };
						const double bz{ static_cast<double>(m.center[2]) - node.center[2] };
						if (std::sqrt(bx * bx + by * by + bz * bz) + m.radius > static_cast<double>(node.radius) * (1.0 + 1.0e-6) + 1.0e-6)
						{
							return fail("葉の球がメンバーの描画の球を包まない");
						}
					}
					if (!cullInfo.empty())
					{
						const MeshletCullInfo& info{ cullInfo[cluster] };
						if (info.lodError < node.minSelfError)
						{
							return fail("葉の minSelfError がメンバーの lodError より大きい");
						}
						const double lx{ static_cast<double>(info.lodCenter[0]) - node.center[0] };
						const double ly{ static_cast<double>(info.lodCenter[1]) - node.center[1] };
						const double lz{ static_cast<double>(info.lodCenter[2]) - node.center[2] };
						if (std::sqrt(lx * lx + ly * ly + lz * lz) + info.lodRadius > static_cast<double>(node.radius) * (1.0 + 1.0e-6) + 1.0e-6)
						{
							return fail("葉の球がメンバーの LOD 球を包まない");
						}
						const bool rootLeaf{ node.maxParentError == FLT_MAX };
						const bool isRoot{ info.parentError > 1.0e30f };
						if (rootLeaf != isRoot)
						{
							return fail("根のクラスタの葉と親の無いクラスタが対応しない");
						}
						if (!rootLeaf)
						{
							const double dx{ static_cast<double>(info.parentCenter[0]) - node.center[0] };
							const double dy{ static_cast<double>(info.parentCenter[1]) - node.center[1] };
							const double dz{ static_cast<double>(info.parentCenter[2]) - node.center[2] };
							if (info.parentError > node.maxParentError || std::sqrt(dx * dx + dy * dy + dz * dz) + info.parentRadius
								> static_cast<double>(node.radius) * (1.0 + 1.0e-6) + 1.0e-6)
							{
								return fail("葉がメンバーの親の誤差・球を包まない");
							}
						}
					}
				}
				continue;
			}
			// 内部ノード: 子 = [firstChild, firstChild + childCount)。球は子を包み、誤差は子の最大以上。
			if (node.childCount == 0)
			{
				return fail("子の無い内部ノード");
			}
			for (uint32_t child = node.firstChild; child < node.firstChild + node.childCount; ++child)
			{
				const MeshletHierarchyNode& c{ nodes[child] };
				const double dx{ static_cast<double>(c.center[0]) - node.center[0] };
				const double dy{ static_cast<double>(c.center[1]) - node.center[1] };
				const double dz{ static_cast<double>(c.center[2]) - node.center[2] };
				if (std::sqrt(dx * dx + dy * dy + dz * dz) + c.radius > static_cast<double>(node.radius) * (1.0 + 1.0e-6) + 1.0e-6
					|| c.maxParentError > node.maxParentError || c.minSelfError < node.minSelfError)
				{
					return fail("内部ノードが子を包まない・誤差が子より小さい");
				}
			}
		}
		for (const uint8_t s : seen)
		{
			if (s == 0)
			{
				return fail("メンバーに無いクラスタがある");
			}
		}
		return true;
	}

	uint32_t MeshletHierarchyDepth(const Span<const uint32_t> words)
	{
		using namespace meshlet_hierarchy;
		if (words.size() < kHeaderWords)
		{
			return 0;
		}
		const uint32_t levelCount{ words[0] };
		const uint32_t nodeCount{ words[1] };
		const uint64_t nodesOffset{ NodesWordOffset(levelCount) };
		if (nodesOffset + uint64_t{ nodeCount } * kNodeWords > words.size())
		{
			return 0;
		}
		const auto* nodes{ reinterpret_cast<const MeshletHierarchyNode*>(words.data() + nodesOffset) };
		// 幅優先の番号なので、親から子へ深さを伝えるだけでよい(子は親より後ろ)。
		std::vector<uint32_t> depth(nodeCount, 0u);
		uint32_t result{ 0 };
		for (uint32_t i = 0; i < nodeCount; ++i)
		{
			const MeshletHierarchyNode& node{ nodes[i] };
			if (node.childCount == 0 || node.firstChild <= i || uint64_t{ node.firstChild } + node.childCount > nodeCount)
			{
				continue; // 葉(壊れた詰め方は検証が弾く)
			}
			for (uint32_t c = node.firstChild; c < node.firstChild + node.childCount; ++c)
			{
				depth[c] = depth[i] + 1;
				result = (std::max)(result, depth[c]);
			}
		}
		return result;
	}

	void RemapMeshletHierarchyMembers(std::vector<uint32_t>& words, const Span<const uint32_t> newIndexOfOld)
	{
		using namespace meshlet_hierarchy;
		if (words.size() < kHeaderWords)
		{
			return;
		}
		const uint64_t membersOffset{ NodesWordOffset(words[0]) + uint64_t{ words[1] } * kNodeWords };
		for (uint64_t i = membersOffset; i < words.size(); ++i)
		{
			words[i] = words[i] < newIndexOfOld.size() ? newIndexOfOld[words[i]] : 0xFFFFFFFFu;
		}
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
		view.meshletBoxes = Span<const MeshletOcclusionBox>{ meshletBoxes.data(), meshletBoxes.size() };
		view.meshletHierarchy = Span<const uint32_t>{ meshletHierarchy.data(), meshletHierarchy.size() };
		view.foliage = Span<const FoliageVertexData>{ foliageVertices.data(), foliageVertices.size() };
		view.vertexAttributes = Span<const StaticMeshVertexAttributes>{ vertexAttributes.data(), vertexAttributes.size() };
		view.vertexAttributeFlags = vertexAttributes.empty() ? 0u : vertexAttributeFlags;
		view.defaultMaterials = Span<const Guid>{ defaultMaterials.data(), defaultMaterials.size() };
		view.collisionHulls = Span<const CollisionHullRange>{ collisionHulls.data(), collisionHulls.size() };
		view.collisionHullPoints =
			Span<const CollisionHullPoint>{ collisionHullPoints.data(), collisionHullPoints.size() };
		view.collisionHullIndices = Span<const uint32_t>{ collisionHullIndices.data(), collisionHullIndices.size() };
		view.collisionFlags = collisionFlags;
		view.complexPositions = Span<const CollisionHullPoint>{ complexPositions.data(), complexPositions.size() };
		view.complexIndices = Span<const uint32_t>{ complexIndices.data(), complexIndices.size() };
		view.collisionDefault = collisionDefault;
		view.collisionHash = ComputeCollisionHash(*this);
		view.hasRenderData = !vertices.empty();
		view.hasHullPoints = !collisionHullPoints.empty();
		view.hasComplexCollision = !complexPositions.empty() && !complexIndices.empty();
		return view;
	}

	void LoadedRenderMesh::EvictRenderBulk() noexcept
	{
		// 描画グループ(頂点/index/meshlet 群/植生)だけ解放する。payload(subMeshes/ハル表/フラグ)と
		// 物理グループ(bulk 6,7,9)は常駐のまま=物理/可視化/再バインドは動き続ける。
		view.vertices = {};
		view.packedVertexStream = {};
		view.indices = {};
		view.meshlets = {};
		view.meshletVertices = {};
		view.streaming.rootBlock = {};
		view.streaming.fallbackIndices = {};
		view.meshletTriangles = {};
		view.meshletCullInfo = {};
		view.meshletBoxes = {};
		view.streaming.clusterBoxes = {};
		view.foliage = {};
		view.meshletHierarchy = {};
		view.vertexAttributes = {}; // flags は残す(「持つ」は evict 後も真。RenderMeshView::vertexAttributeFlags)
		for (uint32_t i{ 0 }; i < mesh_bulk::kCount; ++i)
		{
			if (mesh_bulk::IsRenderChunk(i))
			{
				bulk[i].clear();
				bulk[i].shrink_to_fit();
			}
		}
		renderResident = false;
	}

	void LoadedRenderMesh::EvictPhysicsBulk() noexcept
	{
		// 物理グループ(凸包点列・complex)だけ解放する。ハル表(payload)は残るので「凸包があるか」は
		// 判定でき、点列だけ再取得(EnsureCpuBulk)できる。描画グループには触れない。
		view.collisionHullPoints = {};
		view.complexPositions = {};
		view.complexIndices = {};
		for (uint32_t i{ 0 }; i < mesh_bulk::kCount; ++i)
		{
			if (mesh_bulk::IsPhysicsChunk(i))
			{
				bulk[i].clear();
				bulk[i].shrink_to_fit();
			}
		}
		physicsResident = false;
	}

	void LoadedRenderMesh::AdoptRenderBulkFrom(LoadedRenderMesh& fresh) noexcept
	{
		if (!fresh.renderResident)
		{
			return;
		}
		for (uint32_t i{ 0 }; i < mesh_bulk::kCount; ++i)
		{
			if (mesh_bulk::IsRenderChunk(i))
			{
				bulk[i] = std::move(fresh.bulk[i]);
			}
		}
		// span は fresh の view から引き継ぐ(実体は move 済みバッファ = アドレス不変)。
		view.vertices = fresh.view.vertices;
		view.packedVertexStream = fresh.view.packedVertexStream;
		view.packedVertexCount = fresh.view.packedVertexCount;
		view.indices = fresh.view.indices;
		view.meshlets = fresh.view.meshlets;
		view.meshletVertices = fresh.view.meshletVertices;
		view.meshletTriangles = fresh.view.meshletTriangles;
		view.meshletCullInfo = fresh.view.meshletCullInfo;
		view.meshletBoxes = fresh.view.meshletBoxes;
		view.streaming.clusterBoxes = fresh.view.streaming.clusterBoxes;
		view.foliage = fresh.view.foliage;
		view.vertexAttributes = fresh.view.vertexAttributes;
		view.meshletHierarchy = fresh.view.meshletHierarchy;
		view.vertexAttributeFlags = fresh.view.vertexAttributeFlags;
		view.streaming.rootBlock = fresh.view.streaming.rootBlock;
		view.streaming.fallbackIndices = fresh.view.streaming.fallbackIndices;
		renderResident = true;
		fresh.EvictRenderBulk();
	}

	void LoadedRenderMesh::AdoptPhysicsBulkFrom(LoadedRenderMesh& fresh) noexcept
	{
		if (!fresh.physicsResident)
		{
			return;
		}
		for (uint32_t i{ 0 }; i < mesh_bulk::kCount; ++i)
		{
			if (mesh_bulk::IsPhysicsChunk(i))
			{
				bulk[i] = std::move(fresh.bulk[i]);
			}
		}
		view.collisionHullPoints = fresh.view.collisionHullPoints;
		view.complexPositions = fresh.view.complexPositions;
		view.complexIndices = fresh.view.complexIndices;
		physicsResident = true;
		fresh.EvictPhysicsBulk();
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
		// ページ化メッシュの読み込みと検証(MeshStreaming.md §4.7)。ページ本体は読まず、チャンク参照だけ持つ。
		[[nodiscard]] bool OpenPagedMeshPayload(const AssetFileHeader& header, const char8_t* path,
			const ProductView<MeshProduct>& blob, const MeshProduct& product, LoadedRenderMesh& outMesh)
		{
			MeshStreamingView& streaming{ outMesh.view.streaming };
			if (product.vertexCount != 0 || product.indexCount != 0 || product.meshletCount != 0 || product.foliageVertexCount != 0
				|| product.vertexAttributeCount != 0 || (product.productFlags & kMeshProductFlagNoRenderData) != 0)
			{
				return false; // ページ化と LOD0 のデータ・strip は両立しない
			}
			if (!ResolveInto(blob, product.streamingPages, streaming.pages)
				|| !ResolveInto(blob, product.streamingDependencies, streaming.dependencies)
				|| !ResolveInto(blob, product.streamingFallbackRanges, streaming.fallbackRanges))
			{
				return false;
			}
			if (product.streamingPageChunk >= header.bulkChunks.size() || product.streamingRootChunk >= header.bulkChunks.size()
				|| product.streamingFallbackIndexChunk >= header.bulkChunks.size())
			{
				return false;
			}
			std::vector<std::byte>& rootStorage{ outMesh.bulk[mesh_bulk::kStreamingRoot] };
			if (!ReadAssetBulkChunk(path, header.bulkChunks[product.streamingRootChunk], rootStorage))
			{
				return false;
			}
			Span<const uint32_t> fallbackIndices{};
			if (!ReadBulkSpan(path, header, product.streamingFallbackIndexChunk, product.streamingFallbackIndexCount,
					outMesh.bulk[mesh_bulk::kStreamingFallbackIndices], fallbackIndices))
			{
				return false;
			}

			const MeshStreamingRootLayout& root{ product.streamingRoot };
			const uint32_t clusterCount{ product.streamingClusterCount };
			const uint64_t rootSize{ rootStorage.size() };
			// 区画の並び・終端は 64 bit で確かめる(壊れた offset の 32 bit 折り返しで範囲外を指したまま通さない)。
			// ストリーミングヘッダの flags(bit1 = 直後にクラスタの遮蔽の箱。無い = 古い cook = 箱なし)。並びの検証が bit と区画の一致も見る。
			uint32_t streamFlags{ 0 };
			if (uint64_t{ root.streamHeaderOffset } + 16u <= rootSize)
			{
				std::memcpy(&streamFlags, rootStorage.data() + root.streamHeaderOffset + 12u, sizeof(streamFlags));
			}
			const bool clusterBoxes{ (streamFlags & kMeshStreamingHeaderFlagClusterBoxes) != 0 };
			const bool leafMarker{ (streamFlags & kMeshStreamingHeaderFlagLeafMarker) != 0 };
			const bool rootOk{ product.streamingRootClusterCount <= clusterCount
				&& ValidateMeshStreamingRootLayout(root, clusterCount, rootSize, clusterBoxes) };
			if (!rootOk)
			{
				return false;
			}
			streaming.clusterBoxes = clusterBoxes
				? Span<const MeshletOcclusionBox>{ reinterpret_cast<const MeshletOcclusionBox*>(rootStorage.data() + root.streamHeaderOffset + 16u),
					clusterCount }
				: Span<const MeshletOcclusionBox>{};
			const uint64_t pageDataSize{ header.bulkChunks[product.streamingPageChunk].rawSize };
			uint32_t expectedCluster{ product.streamingRootClusterCount };
			for (size_t p = 0; p < streaming.pages.size(); ++p)
			{
				const MeshStreamingPage& page{ streaming.pages[p] };
				const bool pageOk{ page.dataSize <= kMeshStreamingPageBytes && (page.dataOffset % 16u) == 0
					&& uint64_t{ page.dataOffset } + page.dataSize <= pageDataSize
					&& page.firstCluster == expectedCluster && uint64_t{ page.firstCluster } + page.clusterCount <= clusterCount
					&& page.vertexDataOffset % 16u == 0
					&& uint64_t{ page.vertexRefCount + page.triangleCount } * 4u <= page.vertexDataOffset
					&& uint64_t{ page.vertexDataOffset } + uint64_t{ page.vertexCount } * 16u == page.dataSize
					&& uint64_t{ page.firstDependency } + page.dependencyCount <= streaming.dependencies.size() };
				if (!pageOk)
				{
					return false;
				}
				for (uint32_t d = 0; d < page.dependencyCount; ++d)
				{
					if (streaming.dependencies[page.firstDependency + d] >= p)
					{
						return false; // 依存は前のページだけ(§4.3)
					}
				}
				expectedCluster += page.clusterCount;
			}
			if (expectedCluster != clusterCount || streaming.fallbackRanges.size() != outMesh.view.subMeshes.size())
			{
				return false;
			}
			for (const StaticMeshSubMesh& range : streaming.fallbackRanges)
			{
				if (uint64_t{ range.firstIndex } + range.indexCount > fallbackIndices.size())
				{
					return false;
				}
			}
			for (const uint32_t index : fallbackIndices)
			{
				if (index >= product.streamingFallbackVertexCount)
				{
					return false;
				}
			}
			// 根ブロックの中身(クラスタヘッダ・カリング情報のページ番号・根のクラスタデータ・代用形状)。サイズが合っていても値が
			// 範囲外なら GPU が別メッシュの常駐表や別の領域を読むので、ここで全部確かめる(fail-loud)。
			const uint32_t rootVertexBase{ (root.vertexDataOffset - kPackedMeshVertexHeaderBytes) / kPackedMeshVertexStride };
			const uint64_t rootVertexEnd{ uint64_t{ rootVertexBase } + root.vertexCount };
			if (product.streamingFallbackVertexCount > rootVertexEnd || product.streamingFallbackVertexCount < rootVertexBase)
			{
				return false;
			}
			for (const uint32_t index : fallbackIndices)
			{
				if (index < rootVertexBase)
				{
					return false; // 代用形状は根の頂点だけを指す(ヘッダやカリング情報を頂点として読ませない)
				}
			}
			const auto* const headers{ reinterpret_cast<const StaticMeshMeshlet*>(rootStorage.data() + root.meshletViewOffset) };
			const auto* const cullInfos{ reinterpret_cast<const MeshletCullInfo*>(rootStorage.data() + root.cullInfoOffset) };
			const auto* const viewWords{ reinterpret_cast<const uint32_t*>(rootStorage.data() + root.meshletViewOffset) };
			const uint32_t dataBegin{ (root.clusterDataOffset - root.meshletViewOffset) / 4u };
			const uint32_t dataEnd{ (root.vertexDataOffset - root.meshletViewOffset) / 4u };
			const uint32_t pageCount{ static_cast<uint32_t>(streaming.pages.size()) };
			const uint32_t maxSlot{ MaxMaterialSlotOf(outMesh.view.subMeshes) };
			uint32_t pageOfCluster{ kMeshStreamingNoPage };
			uint32_t nextPage{ 0 };
			for (uint32_t c = 0; c < clusterCount; ++c)
			{
				const StaticMeshMeshlet& clusterHeader{ headers[c] };
				const uint32_t vertexCount{ clusterHeader.counts & 0xFFu };
				const uint32_t triangleCount{ (clusterHeader.counts >> 8) & 0xFFu };
				if (vertexCount == 0 || triangleCount == 0 || vertexCount > kMeshletMaxVerticesLimit || triangleCount > kMeshletMaxTriangles)
				{
					return false;
				}
				// 多材質クラスタの範囲表は三角形語の直後(MeshletMultiMaterialClusters.md F2 / F3)。ヘッダだけで分かる不整合 = 範囲数が 2..64 の外・
				// 単一材質の slot がサブメッシュの slot の最大を超える はここで拒む(表の中身は根なら下で、ページなら導入時に見る)。
				const uint32_t tableWords{ MeshletMaterialTableWords(clusterHeader) };
				if (MeshletIsMultiMaterial(clusterHeader) ? (tableWords < 2 || tableWords > kMeshletMaxMaterialRanges)
					: MeshletSingleMaterialSlot(clusterHeader) > maxSlot)
				{
					ZEN_LOG(LogMeshCook, Error, u8"{}: クラスタ {} の材質の欄が壊れている(範囲数か slot が範囲外)", path, c);
					return false;
				}
				while (nextPage < pageCount && streaming.pages[nextPage].firstCluster <= c)
				{
					pageOfCluster = nextPage++;
				}
				uint32_t selfPage;
				uint32_t childPage;
				std::memcpy(&selfPage, &cullInfos[c]._pad0, sizeof(selfPage));
				std::memcpy(&childPage, &cullInfos[c]._pad1, sizeof(childPage));
				if (childPage != kMeshStreamingNoPage && !(leafMarker && childPage == kMeshStreamingNoChild) && childPage >= pageCount)
				{
					return false;
				}
				if (c < product.streamingRootClusterCount)
				{
					// 根のクラスタ: 根ブロックのクラスタデータを指し、頂点参照は根の頂点の中。
					if (selfPage != kMeshStreamingNoPage || clusterHeader.vertexOffset < dataBegin || uint64_t{ clusterHeader.vertexOffset } + vertexCount > dataEnd
						|| clusterHeader.triangleOffset < dataBegin || uint64_t{ clusterHeader.triangleOffset } + triangleCount + tableWords > dataEnd)
					{
						return false;
					}
					for (uint32_t v = 0; v < vertexCount; ++v)
					{
						const uint32_t vertex{ viewWords[clusterHeader.vertexOffset + v] };
						if (vertex < rootVertexBase || vertex >= rootVertexEnd)
						{
							return false;
						}
					}
					for (uint32_t t = 0; t < triangleCount; ++t)
					{
						const uint32_t packed{ viewWords[clusterHeader.triangleOffset + t] };
						if ((packed >> 24) != 0 || (packed & 0xFFu) >= vertexCount || ((packed >> 8) & 0xFFu) >= vertexCount
							|| ((packed >> 16) & 0xFFu) >= vertexCount)
						{
							return false;
						}
					}
				}
				else
				{
					// ページのクラスタ: 自分のページ番号と一致し、ヘッダはページ先頭からの相対で区画の中(本体は読み込み時に確かめる)。
					if (pageOfCluster == kMeshStreamingNoPage || selfPage != pageOfCluster)
					{
						return false;
					}
					const MeshStreamingPage& page{ streaming.pages[pageOfCluster] };
					if (uint64_t{ clusterHeader.vertexOffset } + vertexCount > page.vertexRefCount || clusterHeader.triangleOffset < page.vertexRefCount
						|| uint64_t{ clusterHeader.triangleOffset } + triangleCount + tableWords > uint64_t{ page.vertexRefCount } + page.triangleCount)
					{
						return false;
					}
				}
			}

			// 根のクラスタの範囲表の中身(F4-1)。
			{
				std::string tableError{};
				if (!ValidateMeshletMaterialTables(Span<const StaticMeshMeshlet>{ headers, product.streamingRootClusterCount },
					Span<const uint32_t>{ viewWords, dataEnd }, 0, maxSlot, &tableError))
				{
					ZEN_LOG(LogMeshCook, Error, u8"{}: 根のクラスタの範囲表が壊れている: {}", path, reinterpret_cast<const char8_t*>(tableError.c_str()));
					return false;
				}
			}

			streaming.paged = true;
			streaming.rootBlock = Span<const std::byte>{ rootStorage.data(), rootStorage.size() };
			streaming.root = root;
			streaming.fallbackIndices = fallbackIndices;
			streaming.clusterCount = clusterCount;
			streaming.rootClusterCount = product.streamingRootClusterCount;
			streaming.fallbackVertexCount = product.streamingFallbackVertexCount;
			streaming.pageDataSize = pageDataSize;
			streaming.positionBias = product.streamingPositionBias;
			streaming.positionStep = product.streamingPositionStep;
			streaming.lod0VertexCount = product.streamingLod0VertexCount;
			streaming.lod0TriangleCount = product.streamingLod0TriangleCount;
			outMesh.pageChunk = header.bulkChunks[product.streamingPageChunk];
			if (!leafMarker)
			{
				ZEN_LOG(LogMeshCook, Info, u8"{}: 旧ページ化メッシュに LOD0 識別情報が無いため ClusterLod 0 は閾値 0 の近似選択。厳密な LOD0 固定には再 cook が必要", path);
			}
			return true;
		}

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
			// MeshVertexCompression.md 段 A: 詰めた頂点の製品は stride = 16 B。ページ化とは両立しない(ページは自分で詰める)。
			const bool packedVertices{ (product.productFlags & kMeshProductFlagPackedVertexStream) != 0 };
			if (product.vertexStride != (packedVertices ? kPackedMeshVertexStride : static_cast<uint32_t>(sizeof(StaticMeshVertex)))
				|| (packedVertices && (product.productFlags & (kMeshProductFlagPaged | kMeshProductFlagNoRenderData)) != 0))
			{
				return false; // 頂点レイアウト契約が違う
			}
			RenderMeshView& view{ outMesh.view };
			view.packedVertexStream = {};
			view.packedVertexCount = 0;
			view.boundsMin = product.boundsMin;
			view.boundsMax = product.boundsMax;

			// メタ span は payload blob 内を直接指す(payloadBlob は out が保持=view より長生き)。
			// 破損参照は空にせずロード失敗にする(fail-loud)。
			if (!ResolveInto(*blob, product.subMeshes, view.subMeshes)
				|| !ResolveInto(*blob, product.meshletLods, view.meshletLods)
				|| !ResolveInto(*blob, product.defaultMaterials, view.defaultMaterials)
				|| !ResolveInto(*blob, product.subMeshUvDensity, view.subMeshUvDensity)
				|| !ResolveInto(*blob, product.subMeshUv1Density, view.subMeshUv1Density)
				|| !ResolveInto(*blob, product.subMeshBounds, view.subMeshBounds)
				|| !ResolveInto(*blob, product.collisionHulls, view.collisionHulls)
				|| !ResolveInto(*blob, product.collisionHullIndices, view.collisionHullIndices))
			{
				return false;
			}
			view.collisionFlags = product.collisionFlags;
			view.collisionDefault = product.collisionDefault;
			view.collisionHash = product.collisionHash;
			view.hasRenderData = (product.productFlags & kMeshProductFlagNoRenderData) == 0;
			view.hasHullPoints = product.collisionHullPointCount > 0;
			view.hasComplexCollision = product.complexPositionCount > 0 && product.complexIndexCount > 0;

			// ページ化メッシュ: 根ブロックと代用形状だけ読む(ページ本体は読まない)。整合しない product は破損(fail-loud)。
			if ((product.productFlags & kMeshProductFlagPaged) != 0)
			{
				if (!OpenPagedMeshPayload(header, path, *blob, product, outMesh))
				{
					return false;
				}
			}

			// 描画グループ(strip 済み product はカウント 0 = 空 span のまま)。
			if (packedVertices)
			{
				// 頂点の bulk = GPU に置く形。大きさは「ヘッダ + 16 B × 頂点 + 植生 8 B × 植生の数 + 追加属性 8 B × 追加属性の数」と一致すること(fail-loud)。
				std::vector<std::byte>& storage{ outMesh.bulk[mesh_bulk::kVertices] };
				view.vertices = {};
				const uint64_t expected{ uint64_t{ kPackedMeshVertexHeaderBytes } + uint64_t{ product.vertexCount } * kPackedMeshVertexStride
					+ uint64_t{ product.foliageVertexCount } * sizeof(FoliageVertexData)
					+ uint64_t{ product.vertexAttributeCount } * kPackedMeshVertexAttributeStride };
				if (product.vertexCount == 0 || product.vertexChunk >= header.bulkChunks.size()
					|| (product.foliageVertexCount != 0 && product.foliageVertexCount != product.vertexCount)
					|| !ReadAssetBulkChunk(path, header.bulkChunks[product.vertexChunk], storage) || storage.size() != expected)
				{
					return false;
				}
				view.packedVertexStream = Span<const std::byte>{ storage.data(), storage.size() };
				view.packedVertexCount = product.vertexCount;
			}
			else if (!ReadBulkSpan(path, header, product.vertexChunk, product.vertexCount, outMesh.bulk[mesh_bulk::kVertices], view.vertices))
			{
				return false;
			}
			if (!ReadBulkSpan(path, header, product.indexChunk, product.indexCount, outMesh.bulk[mesh_bulk::kIndices], view.indices))
			{
				return false;
			}
			// meshlet 群(空 = レガシー描画へフォールバック。cull info は DAG 無しなら空)。
			if (!ReadBulkSpan(path, header, product.meshletChunk, product.meshletCount, outMesh.bulk[mesh_bulk::kMeshlets], view.meshlets)
				|| !ReadBulkSpan(path, header, product.meshletVertexChunk, product.meshletVertexCount, outMesh.bulk[mesh_bulk::kMeshletVertices], view.meshletVertices)
				|| !ReadBulkSpan(path, header, product.meshletTriangleChunk, product.meshletTriangleCount, outMesh.bulk[mesh_bulk::kMeshletTriangles], view.meshletTriangles)
				|| !ReadBulkSpan(path, header, product.meshletCullInfoChunk, product.meshletCullInfoCount, outMesh.bulk[mesh_bulk::kMeshletCullInfo], view.meshletCullInfo))
			{
				return false;
			}
			// 非ページ化のクラスタの材質(単一材質の slot・多材質の範囲表。MeshletMultiMaterialClusters.md F4-1)。
			{
				std::string tableError{};
				if (!ValidateMeshletMaterialTables(view.meshlets, view.meshletTriangles, 0, MaxMaterialSlotOf(view.subMeshes), &tableError))
				{
					ZEN_LOG(LogMeshCook, Error, u8"{}: クラスタの材質が壊れている: {}", path, reinterpret_cast<const char8_t*>(tableError.c_str()));
					return false;
				}
			}
			// クラスタの遮蔽の箱(非ページ化。RenderPipeline.md §2-1-h)。行が無い(古い cook)・空 = 箱なし。数が合わない行は破損として
			// エラーを出して箱なしで描く(箱は遮蔽の判定を細かくするだけ = 無くても描画は正しい)。
			outMesh.bulk[mesh_bulk::kMeshletBoxes].clear();
			view.meshletBoxes = {};
			if (product.meshletCount != 0 && mesh_bulk::kMeshletBoxes < header.bulkChunks.size()
				&& header.bulkChunks[mesh_bulk::kMeshletBoxes].rawSize != 0)
			{
				std::vector<std::byte>& storage{ outMesh.bulk[mesh_bulk::kMeshletBoxes] };
				if (!ReadAssetBulkChunk(path, header.bulkChunks[mesh_bulk::kMeshletBoxes], storage)
					|| storage.size() != static_cast<size_t>(product.meshletCount) * sizeof(MeshletOcclusionBox))
				{
					ZEN_LOG(LogMeshCook, Error, u8"{}: クラスタの遮蔽の箱のチャンクが読めないか数が合わない。箱なしで描く", path);
					storage.clear();
				}
				else
				{
					view.meshletBoxes = Span<const MeshletOcclusionBox>{
						reinterpret_cast<const MeshletOcclusionBox*>(storage.data()), product.meshletCount };
				}
			}
			// 植生頂点ストリーム(集合体 cook のみ非空。頂点数と一致しないものは無視 = 風なし)。詰めた形では頂点の bulk の中(ここでは読まない)。
			if (!packedVertices
				&& !ReadBulkSpan(path, header, product.foliageChunk, product.foliageVertexCount, outMesh.bulk[mesh_bulk::kFoliage], view.foliage))
			{
				return false;
			}
			if (view.foliage.size() != view.vertices.size())
			{
				view.foliage = {};
			}
			// 追加の頂点属性(VertexColorUv1.md §2.3)。植生と違い、数・flags が合わない製品は破損として失敗する
			// (黙って既定値で描くと「色が出ない」が原因不明になる)。
			if (!packedVertices && !ReadBulkSpan(path, header, product.vertexAttributeChunk, product.vertexAttributeCount,
				outMesh.bulk[mesh_bulk::kVertexAttributes], view.vertexAttributes))
			{
				return false;
			}
			if (product.vertexAttributeCount != 0 && (product.vertexAttributeCount != product.vertexCount
				|| product.vertexAttributeFlags == 0 || (product.vertexAttributeFlags & ~kMeshVertexAttributeAll) != 0))
			{
				return false;
			}
			if (product.vertexAttributeCount == 0 && product.vertexAttributeFlags != 0)
			{
				return false;
			}
			view.vertexAttributeFlags = product.vertexAttributeFlags;
			// 階層カリングの木(MeshletHierarchyCull.md §2.1)。不変条件が崩れていればエラーを出して木なし(描画は続く = 全部を判定する)。
			if (!ReadBulkSpan(path, header, product.meshletHierarchyChunk, product.meshletHierarchyWordCount,
				outMesh.bulk[mesh_bulk::kMeshletHierarchy], view.meshletHierarchy))
			{
				// 木だけが読めない = 木なしで描く(メッシュのロードは失敗させない)。
				ZEN_LOG(LogMeshCook, Error, u8"{}: 階層カリングの木のチャンクが読めない。木なしで描く", path);
				outMesh.bulk[mesh_bulk::kMeshletHierarchy] = {};
				view.meshletHierarchy = {};
			}
			if (!view.meshletHierarchy.empty())
			{
				const bool paged{ (product.productFlags & kMeshProductFlagPaged) != 0 };
				const uint32_t clusterCount{ paged ? view.streaming.clusterCount : static_cast<uint32_t>(view.meshlets.size()) };
				// カリング情報: 非ページ化は bulk、ページ化は根ブロックの中(クラスタ数ぶん)。
				Span<const MeshletCullInfo> cullInfo{ view.meshletCullInfo };
				if (paged && uint64_t{ view.streaming.root.cullInfoOffset } + uint64_t{ clusterCount } * sizeof(MeshletCullInfo)
					<= view.streaming.rootBlock.size())
				{
					cullInfo = Span<const MeshletCullInfo>{ reinterpret_cast<const MeshletCullInfo*>(
						view.streaming.rootBlock.data() + view.streaming.root.cullInfoOffset), clusterCount };
				}
				// 描画の球(クラスタヘッダ): 非ページ化は meshlets、ページ化は根ブロックの先頭(全クラスタのヘッダ)。
				Span<const StaticMeshMeshlet> meshlets{ paged ? Span<const StaticMeshMeshlet>{} : view.meshlets };
				if (paged && uint64_t{ view.streaming.root.meshletViewOffset } + uint64_t{ clusterCount } * sizeof(StaticMeshMeshlet)
					<= view.streaming.rootBlock.size())
				{
					meshlets = Span<const StaticMeshMeshlet>{ reinterpret_cast<const StaticMeshMeshlet*>(
						view.streaming.rootBlock.data() + view.streaming.root.meshletViewOffset), clusterCount };
				}
				const char* reason{ nullptr };
				if (!ValidateMeshletHierarchy(view.meshletHierarchy, clusterCount, &reason, cullInfo, meshlets))
				{
					ZEN_LOG(LogMeshCook, Error, u8"{}: 階層カリングの木が壊れている({})。木なしで描く", path, reason);
					view.meshletHierarchy = {};
				}
			}
			// 物理グループ(凸包点列・complex)。描画と独立に常駐/解放(Collision.md D2)。
			if (!ReadBulkSpan(path, header, product.collisionHullPointChunk, product.collisionHullPointCount, outMesh.bulk[mesh_bulk::kCollisionHullPoints], view.collisionHullPoints)
				|| !ReadBulkSpan(path, header, product.complexPositionChunk, product.complexPositionCount, outMesh.bulk[mesh_bulk::kComplexPositions], view.complexPositions)
				|| !ReadBulkSpan(path, header, product.complexIndexChunk, product.complexIndexCount, outMesh.bulk[mesh_bulk::kComplexIndices], view.complexIndices))
			{
				return false;
			}
			// ハル表が点列の範囲外を指す product は破損(fail-loud)。
			for (const CollisionHullRange& hull : view.collisionHulls)
			{
				if (static_cast<size_t>(hull.pointOffset) + hull.pointCount > view.collisionHullPoints.size())
				{
					return false;
				}
			}
			outMesh.renderResident = view.hasRenderData;
			outMesh.physicsResident = true;
			return true;
		}
	}

	bool ReadMeshAsset(
		const AssetFileHeader& header, ProductStorage&& payload, const char8_t* path,
		LoadedRenderMesh& outMesh)
	{
		outMesh = LoadedRenderMesh{};
		if (header.assetTypeId != AssetTypeIds::kStaticMesh)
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
		if (!header || header->assetTypeId != AssetTypeIds::kStaticMesh)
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
		const bool packedVertices{ !view.packedVertexStream.empty() };
		if (packedVertices)
		{
			// 詰めた頂点の製品(MeshVertexCompression.md 段 A): fp32 へ復号する(量子化済みの値。道具・テスト用)。追加属性は頂点の bulk の中。
			if (!DecodePackedMeshVertexStream(view.packedVertexStream, view.packedVertexCount, outMesh.vertices))
			{
				return false;
			}
			uint32_t attributeOffset{ 0 };
			std::memcpy(&attributeOffset, view.packedVertexStream.data() + kPackedMeshVertexHeaderAttributeOffset, sizeof(attributeOffset));
			outMesh.vertexAttributes.clear();
			outMesh.vertexAttributeFlags = 0;
			if (attributeOffset != 0 && view.vertexAttributeFlags != 0
				&& uint64_t{ attributeOffset } + uint64_t{ view.packedVertexCount } * kPackedMeshVertexAttributeStride <= view.packedVertexStream.size())
			{
				outMesh.vertexAttributes.assign(view.packedVertexCount, StaticMeshVertexAttributes{});
				for (uint32_t i = 0; i < view.packedVertexCount; ++i)
				{
					const std::byte* in{ view.packedVertexStream.data() + attributeOffset + static_cast<size_t>(i) * kPackedMeshVertexAttributeStride };
					uint16_t uv1[2]{};
					std::memcpy(outMesh.vertexAttributes[i].color0, in, 4);
					std::memcpy(uv1, in + 4, sizeof(uv1));
					outMesh.vertexAttributes[i].uv1[0] = MeshVertexHalfToFloat(uv1[0]);
					outMesh.vertexAttributes[i].uv1[1] = MeshVertexHalfToFloat(uv1[1]);
				}
				outMesh.vertexAttributeFlags = view.vertexAttributeFlags;
			}
		}
		// 追加の頂点属性(頂点カラー / UV1)も複製する: 落とすと cook し直し(テストの計測)で継ぎ目の判定と属性誤差が元と変わり、
		// 描画(StaticMeshRenderResource)でも属性が無いメッシュとして積まれる。
		if (!packedVertices)
		{
			outMesh.vertexAttributes.assign(view.vertexAttributes.begin(), view.vertexAttributes.end());
			outMesh.vertexAttributeFlags = view.vertexAttributes.empty() ? 0u : view.vertexAttributeFlags;
		}
		outMesh.indices.assign(view.indices.begin(), view.indices.end());
		outMesh.subMeshes.assign(view.subMeshes.begin(), view.subMeshes.end());
		outMesh.boundsMin = view.boundsMin;
		outMesh.boundsMax = view.boundsMax;
		outMesh.meshlets.assign(view.meshlets.begin(), view.meshlets.end());
		outMesh.meshletVertices.assign(view.meshletVertices.begin(), view.meshletVertices.end());
		outMesh.meshletTriangles.assign(view.meshletTriangles.begin(), view.meshletTriangles.end());
		outMesh.meshletLods.assign(view.meshletLods.begin(), view.meshletLods.end());
		outMesh.meshletCullInfo.assign(view.meshletCullInfo.begin(), view.meshletCullInfo.end());
		outMesh.meshletBoxes.assign(view.meshletBoxes.begin(), view.meshletBoxes.end());
		outMesh.meshletHierarchy.assign(view.meshletHierarchy.begin(), view.meshletHierarchy.end());
		outMesh.defaultMaterials.assign(view.defaultMaterials.begin(), view.defaultMaterials.end());
		outMesh.collisionHulls.assign(view.collisionHulls.begin(), view.collisionHulls.end());
		outMesh.collisionHullPoints.assign(view.collisionHullPoints.begin(), view.collisionHullPoints.end());
		outMesh.collisionHullIndices.assign(view.collisionHullIndices.begin(), view.collisionHullIndices.end());
		outMesh.collisionFlags = view.collisionFlags;
		outMesh.complexPositions.assign(view.complexPositions.begin(), view.complexPositions.end());
		outMesh.complexIndices.assign(view.complexIndices.begin(), view.complexIndices.end());
		outMesh.collisionDefault = view.collisionDefault;
		return true;
	}
}

// モジュール宣言(登録 + 静的リンクアンカー + DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
#include <ZnCore/Modules/ModuleManager.h>
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, MeshCook)
