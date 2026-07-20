#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshCook.products.generated.h>
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshElements.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnAsset/AssetFile.h>
#include <cfloat>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace zen
{
	namespace
	{
		// StaticMeshVertex の完全一致(ビット等価)ハッシュ/比較。32B 連続・パディング無しが前提。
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
	}
}

namespace zen
{
	RenderMeshData BuildRenderMesh(const MeshDescriptor& mesh)
	{
		RenderMeshData out{};

		const uint32_t faceVertexCount{ static_cast<uint32_t>(mesh.GetFaceVertexCount()) };

		float minX{ FLT_MAX }, minY{ FLT_MAX }, minZ{ FLT_MAX };
		float maxX{ -FLT_MAX }, maxY{ -FLT_MAX }, maxZ{ -FLT_MAX };

		// face-vertex を (pos,normal,uv) 完全一致で溶接する。face-vertex index → 溶接後の頂点 index。
		// 同位置でも normal/uv が違えば別頂点として残る(UVシーム/ハードエッジを保持)。
		std::vector<uint32_t> remap(faceVertexCount);
		std::unordered_map<StaticMeshVertex, uint32_t, StaticMeshVertexHash, StaticMeshVertexEqual> uniqueVertices{};
		uniqueVertices.reserve(faceVertexCount);

		for (uint32_t i = 0; i < faceVertexCount; ++i)
		{
			const MeshFaceVertexId faceVertex{ i };
			const Vector3f position{ mesh.GetPointPosition(mesh.GetFaceVertexPoint(faceVertex)) };
			const Vector3f normal{ mesh.HasFaceVertexNormal(faceVertex)
				? mesh.GetFaceVertexNormal(faceVertex) : Vector3f{ 0.0f, 0.0f, 1.0f } };

			StaticMeshVertex vertex{};
			vertex.position[0] = position.GetX();
			vertex.position[1] = position.GetY();
			vertex.position[2] = position.GetZ();
			vertex.normal[0] = normal.GetX();
			vertex.normal[1] = normal.GetY();
			vertex.normal[2] = normal.GetZ();
			if (mesh.HasFaceVertexTexCoord(faceVertex, 0))
			{
				const MeshTexCoord2f uv{ mesh.GetFaceVertexTexCoord(faceVertex, 0) };
				vertex.uv[0] = uv.u;
				vertex.uv[1] = uv.v;
			}
			else
			{
				vertex.uv[0] = 0.0f;
				vertex.uv[1] = 0.0f;
			}

			const auto [it, inserted]{ uniqueVertices.try_emplace(vertex, static_cast<uint32_t>(out.vertices.size())) };
			if (inserted)
			{
				out.vertices.push_back(vertex);
			}
			remap[i] = it->second;

			minX = position.GetX() < minX ? position.GetX() : minX;
			minY = position.GetY() < minY ? position.GetY() : minY;
			minZ = position.GetZ() < minZ ? position.GetZ() : minZ;
			maxX = position.GetX() > maxX ? position.GetX() : maxX;
			maxY = position.GetY() > maxY ? position.GetY() : maxY;
			maxZ = position.GetZ() > maxZ ? position.GetZ() : maxZ;
		}

		// polygon group ごとに三角形を集約して submesh にする(無効グループは末尾の既定 submesh)。
		// index は溶接後の頂点を指す(remap)。
		const uint32_t groupCount{ static_cast<uint32_t>(mesh.GetPolygonGroupCount()) };
		std::vector<std::vector<uint32_t>> indicesByGroup(static_cast<size_t>(groupCount) + 1);

		for (const MeshPolygon& polygon : mesh.GetPolygons())
		{
			const uint32_t group{ polygon.polygonGroup.IsValid() ? polygon.polygonGroup.GetValue() : groupCount };
			const uint32_t first{ polygon.firstFaceVertex.GetValue() };
			std::vector<uint32_t>& indices{ indicesByGroup[group] };
			for (uint32_t k = 1; k + 1 < polygon.faceVertexCount; ++k)
			{
				indices.push_back(remap[first]);
				indices.push_back(remap[first + k]);
				indices.push_back(remap[first + k + 1]);
			}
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

		if (faceVertexCount > 0)
		{
			out.boundsMin = Vector3f{ minX, minY, minZ };
			out.boundsMax = Vector3f{ maxX, maxY, maxZ };
		}
		return out;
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
			product.boundsMinX = mesh.boundsMin.GetX();
			product.boundsMinY = mesh.boundsMin.GetY();
			product.boundsMinZ = mesh.boundsMin.GetZ();
			product.boundsMaxX = mesh.boundsMax.GetX();
			product.boundsMaxY = mesh.boundsMax.GetY();
			product.boundsMaxZ = mesh.boundsMax.GetZ();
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
		}
		const std::vector<std::byte> payloadBytes{ builder.Finish() };
		const Span<const std::byte> payload{ payloadBytes.data(), payloadBytes.size() };
		const Span<const std::byte> bulks[6]{
			{ reinterpret_cast<const std::byte*>(mesh.vertices.data()), mesh.vertices.size() * sizeof(StaticMeshVertex) },
			{ reinterpret_cast<const std::byte*>(mesh.indices.data()), mesh.indices.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(mesh.meshlets.data()), mesh.meshlets.size() * sizeof(StaticMeshMeshlet) },
			{ reinterpret_cast<const std::byte*>(mesh.meshletVertices.data()), mesh.meshletVertices.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(mesh.meshletTriangles.data()), mesh.meshletTriangles.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(mesh.meshletCullInfo.data()), mesh.meshletCullInfo.size() * sizeof(MeshletCullInfo) },
		};

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = kStaticMeshAssetTypeId;
		header.schemaVersion = ProductTraits<MeshProduct>::kVersion; // version スロット=ProductVersion(診断用)
		return SaveAssetFile(path, header, payload, Span<const Span<const std::byte>>{ bulks, 6 });
	}

	namespace
	{
		/** bulk チャンクを要素数ぶんの POD 配列へ読む(サイズ検証込み)。 */
		template<class T>
		[[nodiscard]] bool ReadBulkArray(const char8_t* path, const AssetFileHeader& header,
			uint32_t chunkIndex, uint32_t count, std::vector<T>& out)
		{
			out.clear();
			if (count == 0)
			{
				return true;
			}
			std::vector<std::byte> bytes{};
			if (chunkIndex >= header.bulkChunks.size()
				|| !ReadAssetBulkChunk(path, header.bulkChunks[chunkIndex], bytes)
				|| bytes.size() < static_cast<size_t>(count) * sizeof(T))
			{
				return false;
			}
			out.resize(count);
			std::memcpy(out.data(), bytes.data(), static_cast<size_t>(count) * sizeof(T));
			return true;
		}
	}

	bool ReadMeshAssetFile(const char8_t* path, RenderMeshData& outMesh)
	{
		std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
		if (!header || header->assetTypeId != kStaticMeshAssetTypeId)
		{
			return false;
		}

		std::vector<std::byte> payload{};
		if (!ReadAssetPayload(path, *header, payload))
		{
			return false;
		}

		// version 不一致(レイアウト変更/旧形式)は Open 失敗 = 元ソース(FBX)からの再 import 対象。
		const std::optional<ProductBlobView> view{ ProductBlobView::Open<MeshProduct>(
			Span<const std::byte>{ payload.data(), payload.size() }, ProductTraits<MeshProduct>::kVersion) };
		if (!view)
		{
			return false;
		}
		const MeshProduct& product{ view->Root<MeshProduct>() };
		if (product.vertexStride != sizeof(StaticMeshVertex))
		{
			return false; // 頂点レイアウト契約が違う
		}
		outMesh.boundsMin = Vector3f{ product.boundsMinX, product.boundsMinY, product.boundsMinZ };
		outMesh.boundsMax = Vector3f{ product.boundsMaxX, product.boundsMaxY, product.boundsMaxZ };

		const Span<const StaticMeshSubMesh> subMeshes{ view->Resolve(product.subMeshes) };
		outMesh.subMeshes.assign(subMeshes.begin(), subMeshes.end());
		const Span<const StaticMeshMeshletLod> meshletLods{ view->Resolve(product.meshletLods) };
		outMesh.meshletLods.assign(meshletLods.begin(), meshletLods.end());
		const Span<const Guid> defaultMaterials{ view->Resolve(product.defaultMaterials) };
		outMesh.defaultMaterials.assign(defaultMaterials.begin(), defaultMaterials.end());

		if (!ReadBulkArray(path, *header, product.vertexChunk, product.vertexCount, outMesh.vertices)
			|| !ReadBulkArray(path, *header, product.indexChunk, product.indexCount, outMesh.indices))
		{
			return false;
		}
		// meshlet 群(空 = レガシー描画へフォールバック。cull info は DAG 無しなら空)。
		if (!ReadBulkArray(path, *header, product.meshletChunk, product.meshletCount, outMesh.meshlets)
			|| !ReadBulkArray(path, *header, product.meshletVertexChunk, product.meshletVertexCount, outMesh.meshletVertices)
			|| !ReadBulkArray(path, *header, product.meshletTriangleChunk, product.meshletTriangleCount, outMesh.meshletTriangles)
			|| !ReadBulkArray(path, *header, product.meshletCullInfoChunk, product.meshletCullInfoCount, outMesh.meshletCullInfo))
		{
			return false;
		}
		return true;
	}
}

// 静的リンクアンカー(ビルドシステムが /INCLUDE で参照する。詳細は ModuleBoilerplate.h)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_MODULE_BOILERPLATE(MeshCook)
