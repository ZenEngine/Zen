#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnAsset/AssetTypeIds.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshCook.products.generated.h>
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshElements.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnAsset/AssetFile.h>
#include <cfloat>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <optional>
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
		}
		const std::vector<std::byte> payloadBytes{ builder.Finish() };
		const Span<const std::byte> payload{ payloadBytes.data(), payloadBytes.size() };
		const Span<const std::byte> bulks[8]{
			{ reinterpret_cast<const std::byte*>(mesh.vertices.data()), mesh.vertices.size() * sizeof(StaticMeshVertex) },
			{ reinterpret_cast<const std::byte*>(mesh.indices.data()), mesh.indices.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(mesh.meshlets.data()), mesh.meshlets.size() * sizeof(StaticMeshMeshlet) },
			{ reinterpret_cast<const std::byte*>(mesh.meshletVertices.data()), mesh.meshletVertices.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(mesh.meshletTriangles.data()), mesh.meshletTriangles.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(mesh.meshletCullInfo.data()), mesh.meshletCullInfo.size() * sizeof(MeshletCullInfo) },
			{ reinterpret_cast<const std::byte*>(mesh.complexPositions.data()), mesh.complexPositions.size() * sizeof(CollisionHullPoint) },
			{ reinterpret_cast<const std::byte*>(mesh.complexIndices.data()), mesh.complexIndices.size() * sizeof(uint32_t) },
		};

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = kStaticMeshAssetTypeId;
		header.schemaVersion = ProductTraits<MeshProduct>::kVersion; // version スロット=ProductVersion(診断用)
		return SaveAssetFile(path, header, payload, Span<const Span<const std::byte>>{ bulks, 8 });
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
			const std::optional<ProductBlobView> blob{ ProductBlobView::Open<MeshProduct>(
				Span<const std::byte>{ outMesh.payloadBlob.data(), outMesh.payloadBlob.size() },
				ProductTraits<MeshProduct>::kVersion) };
			if (!blob)
			{
				return false;
			}
			const MeshProduct& product{ blob->Root<MeshProduct>() };
			if (product.vertexStride != sizeof(StaticMeshVertex))
			{
				return false; // 頂点レイアウト契約が違う
			}
			RenderMeshView& view{ outMesh.view };
			view.boundsMin = Vector3f{ product.boundsMinX, product.boundsMinY, product.boundsMinZ };
			view.boundsMax = Vector3f{ product.boundsMaxX, product.boundsMaxY, product.boundsMaxZ };

			// メタ span は payload blob 内を直接指す(payloadBlob は out が保持=view より長生き)。
			view.subMeshes = blob->Resolve(product.subMeshes);
			view.meshletLods = blob->Resolve(product.meshletLods);
			view.defaultMaterials = blob->Resolve(product.defaultMaterials);
			view.collisionHulls = blob->Resolve(product.collisionHulls);
			view.collisionHullPoints = blob->Resolve(product.collisionHullPoints);
			view.collisionHullIndices = blob->Resolve(product.collisionHullIndices);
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
			return true;
		}
	}

	bool ReadMeshAsset(
		const AssetFileHeader& header, const Span<const std::byte> payload, const char8_t* path,
		LoadedRenderMesh& outMesh)
	{
		outMesh = LoadedRenderMesh{};
		if (header.assetTypeId != kStaticMeshAssetTypeId)
		{
			return false;
		}
		// payload は呼び出し側の一時(ResourceManager が Serialize 後に解放)なので所有コピーする
		// (view が blob 内を直接指すため。コピー 1 回はファイル再読込より安い)。
		outMesh.payloadBlob.assign(payload.begin(), payload.end());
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
