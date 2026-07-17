#include <ZnMeshCook/RenderMesh.h>
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshElements.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnAsset/AssetFile.h>
#include <ZnFileSystem/Archive.h>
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
		// meta payload(記述子)。頂点/index/meshlet 本体は bulk。
		BinaryWriter writer{ 3 };
		uint32_t vertexCount{ static_cast<uint32_t>(mesh.vertices.size()) };
		uint32_t indexCount{ static_cast<uint32_t>(mesh.indices.size()) };
		uint32_t vertexStride{ static_cast<uint32_t>(sizeof(StaticMeshVertex)) };
		writer(vertexCount, indexCount, vertexStride);
		float bounds[6]{ mesh.boundsMin.GetX(), mesh.boundsMin.GetY(), mesh.boundsMin.GetZ(),
			mesh.boundsMax.GetX(), mesh.boundsMax.GetY(), mesh.boundsMax.GetZ() };
		for (float& component : bounds)
		{
			writer(component);
		}
		std::vector<StaticMeshSubMesh> subMeshes{ mesh.subMeshes };
		writer(subMeshes);

		// v2: meshlet 記述子(LOD 範囲テーブル+各配列の要素数。本体は bulk 2..4)。
		std::vector<StaticMeshMeshletLod> meshletLods{ mesh.meshletLods };
		uint32_t meshletCount{ static_cast<uint32_t>(mesh.meshlets.size()) };
		uint32_t meshletVertexCount{ static_cast<uint32_t>(mesh.meshletVertices.size()) };
		uint32_t meshletTriangleCount{ static_cast<uint32_t>(mesh.meshletTriangles.size()) };
		writer(meshletLods, meshletCount, meshletVertexCount, meshletTriangleCount);
		// v3: クラスタ LOD DAG のカル専用配列(meshlets と同数の並列。本体は bulk 5)。
		uint32_t meshletCullInfoCount{ static_cast<uint32_t>(mesh.meshletCullInfo.size()) };
		writer(meshletCullInfoCount);

		const Span<const std::byte> payload{ writer.GetData() };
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
		header.schemaVersion = 3;
		return SaveAssetFile(path, header, payload, Span<const Span<const std::byte>>{ bulks, 6 });
	}

	bool ReadMeshAssetFile(const char8_t* path, RenderMeshData& outMesh)
	{
		std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
		if (!header || header->assetTypeId != kStaticMeshAssetTypeId || header->bulkChunks.size() < 2)
		{
			return false;
		}

		std::vector<std::byte> payload{};
		if (!ReadAssetPayload(path, *header, payload))
		{
			return false;
		}

		BinaryReader reader{ std::move(payload), 0, header->schemaVersion };
		uint32_t vertexCount{ 0 }, indexCount{ 0 }, vertexStride{ 0 };
		reader(vertexCount, indexCount, vertexStride);
		float bounds[6]{};
		for (float& component : bounds)
		{
			reader(component);
		}
		reader(outMesh.subMeshes);

		// v2: meshlet 記述子。v1 は空のまま=レガシー描画へフォールバック(壊れない)。
		uint32_t meshletCount{ 0 }, meshletVertexCount{ 0 }, meshletTriangleCount{ 0 };
		uint32_t meshletCullInfoCount{ 0 };
		outMesh.meshletLods.clear();
		if (reader.GetVersion() >= 2)
		{
			reader(outMesh.meshletLods, meshletCount, meshletVertexCount, meshletTriangleCount);
		}
		if (reader.GetVersion() >= 3) // v3: クラスタ LOD DAG のカル専用配列の要素数
		{
			reader(meshletCullInfoCount);
		}
		if (reader.HasError() || vertexStride != sizeof(StaticMeshVertex))
		{
			return false;
		}
		outMesh.boundsMin = Vector3f{ bounds[0], bounds[1], bounds[2] };
		outMesh.boundsMax = Vector3f{ bounds[3], bounds[4], bounds[5] };

		std::vector<std::byte> vertexBytes{};
		std::vector<std::byte> indexBytes{};
		if (!ReadAssetBulkChunk(path, header->bulkChunks[0], vertexBytes)
			|| !ReadAssetBulkChunk(path, header->bulkChunks[1], indexBytes))
		{
			return false;
		}
		if (vertexBytes.size() < static_cast<size_t>(vertexCount) * sizeof(StaticMeshVertex)
			|| indexBytes.size() < static_cast<size_t>(indexCount) * sizeof(uint32_t))
		{
			return false;
		}

		outMesh.vertices.resize(vertexCount);
		std::memcpy(outMesh.vertices.data(), vertexBytes.data(), static_cast<size_t>(vertexCount) * sizeof(StaticMeshVertex));
		outMesh.indices.resize(indexCount);
		std::memcpy(outMesh.indices.data(), indexBytes.data(), static_cast<size_t>(indexCount) * sizeof(uint32_t));

		outMesh.meshlets.clear();
		outMesh.meshletVertices.clear();
		outMesh.meshletTriangles.clear();
		outMesh.meshletCullInfo.clear();
		if (header->schemaVersion >= 2 && meshletCount > 0 && header->bulkChunks.size() >= 5)
		{
			std::vector<std::byte> meshletBytes{};
			std::vector<std::byte> meshletVertexBytes{};
			std::vector<std::byte> meshletTriangleBytes{};
			if (!ReadAssetBulkChunk(path, header->bulkChunks[2], meshletBytes)
				|| !ReadAssetBulkChunk(path, header->bulkChunks[3], meshletVertexBytes)
				|| !ReadAssetBulkChunk(path, header->bulkChunks[4], meshletTriangleBytes))
			{
				return false;
			}
			if (meshletBytes.size() < static_cast<size_t>(meshletCount) * sizeof(StaticMeshMeshlet)
				|| meshletVertexBytes.size() < static_cast<size_t>(meshletVertexCount) * sizeof(uint32_t)
				|| meshletTriangleBytes.size() < static_cast<size_t>(meshletTriangleCount) * sizeof(uint32_t))
			{
				return false;
			}
			outMesh.meshlets.resize(meshletCount);
			std::memcpy(outMesh.meshlets.data(), meshletBytes.data(),
				static_cast<size_t>(meshletCount) * sizeof(StaticMeshMeshlet));
			outMesh.meshletVertices.resize(meshletVertexCount);
			std::memcpy(outMesh.meshletVertices.data(), meshletVertexBytes.data(),
				static_cast<size_t>(meshletVertexCount) * sizeof(uint32_t));
			outMesh.meshletTriangles.resize(meshletTriangleCount);
			std::memcpy(outMesh.meshletTriangles.data(), meshletTriangleBytes.data(),
				static_cast<size_t>(meshletTriangleCount) * sizeof(uint32_t));

			// v3: クラスタ LOD DAG のカル専用配列(meshlets と同数の並列。無い/旧 cook は空 = DAG 無し)。
			if (header->schemaVersion >= 3 && meshletCullInfoCount > 0 && header->bulkChunks.size() >= 6)
			{
				std::vector<std::byte> cullInfoBytes{};
				if (!ReadAssetBulkChunk(path, header->bulkChunks[5], cullInfoBytes))
				{
					return false;
				}
				if (cullInfoBytes.size() < static_cast<size_t>(meshletCullInfoCount) * sizeof(MeshletCullInfo))
				{
					return false;
				}
				outMesh.meshletCullInfo.resize(meshletCullInfoCount);
				std::memcpy(outMesh.meshletCullInfo.data(), cullInfoBytes.data(),
					static_cast<size_t>(meshletCullInfoCount) * sizeof(MeshletCullInfo));
			}
		}
		return true;
	}
}

// 静的リンクアンカー(ビルドシステムが /INCLUDE で参照する。詳細は ModuleBoilerplate.h)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_MODULE_BOILERPLATE(MeshCook)
