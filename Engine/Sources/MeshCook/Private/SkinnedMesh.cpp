#include "ZnMeshCook/RenderMesh.h"
#include <ZnCore/Containers/Span.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnAsset/AssetTypeIds.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnMeshCook/MeshCook.products.generated.h>
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshElements.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/AssertionMacros.h>
#include <cfloat>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		/** 溶接キー = 頂点属性 32B + スキンウェイト 16B(48B 連続・パディング無し)。 */
		struct SkinnedWeldKey final
		{
			StaticMeshVertex vertex;
			SkinWeight weight;
		};
		static_assert(sizeof(SkinnedWeldKey) == 48);

		struct SkinnedWeldKeyHash final
		{
			[[nodiscard]] size_t operator()(const SkinnedWeldKey& key) const noexcept
			{
				const unsigned char* bytes{ reinterpret_cast<const unsigned char*>(&key) };
				size_t hash{ 1469598103934665603ull }; // FNV-1a
				for (size_t i = 0; i < sizeof(SkinnedWeldKey); ++i)
				{
					hash ^= bytes[i];
					hash *= 1099511628211ull;
				}
				return hash;
			}
		};
		struct SkinnedWeldKeyEqual final
		{
			[[nodiscard]] bool operator()(const SkinnedWeldKey& a, const SkinnedWeldKey& b) const noexcept
			{
				return std::memcmp(&a, &b, sizeof(SkinnedWeldKey)) == 0;
			}
		};

		/** bulk チャンクを要素数ぶんの POD 配列へ読む(RenderMesh.cpp の同名ヘルパと同じ)。 */
		template<class T>
		[[nodiscard]] bool ReadSkinnedBulkArray(const char8_t* path, const AssetFileHeader& header,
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

		/** bulk チャンクのバイト列を読み、型付き span を開く(RenderMesh.cpp の ReadBulkSpan と同じ)。 */
		template<class T>
		[[nodiscard]] bool ReadSkinnedBulkSpan(const char8_t* path, const AssetFileHeader& header,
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

	SkinnedRenderMeshView SkinnedRenderMeshData::View() const noexcept
	{
		SkinnedRenderMeshView view{};
		view.base = base.View();
		view.weights = Span<const SkinWeight>{ weights.data(), weights.size() };
		view.skeletonGuid = skeletonGuid;
		view.skinJointPathHashes = Span<const uint64_t>{ skinJointPathHashes.data(), skinJointPathHashes.size() };
		view.inverseBind = Span<const float>{ inverseBind.data(), inverseBind.size() };
		view.jointBounds = Span<const float>{ jointBounds.data(), jointBounds.size() };
		view.quantBoundsMin = quantBoundsMin;
		view.quantBoundsMax = quantBoundsMax;
		return view;
	}

	uint64_t HashJointPath(const std::u8string_view path)
	{
		uint64_t hash{ 1469598103934665603ull }; // FNV-1a 64
		for (const char8_t c : path)
		{
			hash ^= static_cast<uint8_t>(c);
			hash *= 1099511628211ull;
		}
		return hash;
	}

	SkinnedRenderMeshData BuildSkinnedRenderMesh(const MeshDescriptor& mesh, const Span<const SkinWeight> pointWeights)
	{
		SkinnedRenderMeshData out{};
		RenderMeshData& base{ out.base };

		const uint32_t faceVertexCount{ static_cast<uint32_t>(mesh.GetFaceVertexCount()) };

		float minX{ FLT_MAX }, minY{ FLT_MAX }, minZ{ FLT_MAX };
		float maxX{ -FLT_MAX }, maxY{ -FLT_MAX }, maxZ{ -FLT_MAX };

		// face-vertex を (pos,normal,uv,**skinWeight**) 完全一致で溶接する。属性が同値でも
		// ウェイトが異なる control point 由来の頂点は結合しない(結合すると誤スキニング)。
		std::vector<uint32_t> remap(faceVertexCount);
		std::unordered_map<SkinnedWeldKey, uint32_t, SkinnedWeldKeyHash, SkinnedWeldKeyEqual> uniqueVertices{};
		uniqueVertices.reserve(faceVertexCount);

		for (uint32_t i = 0; i < faceVertexCount; ++i)
		{
			const MeshFaceVertexId faceVertex{ i };
			const MeshPointId point{ mesh.GetFaceVertexPoint(faceVertex) };
			const Vector3f position{ mesh.GetPointPosition(point) };
			const Vector3f normal{ mesh.HasFaceVertexNormal(faceVertex)
				? mesh.GetFaceVertexNormal(faceVertex) : Vector3f{ 0.0f, 0.0f, 1.0f } };

			SkinnedWeldKey key{};
			key.vertex.position[0] = position.GetX();
			key.vertex.position[1] = position.GetY();
			key.vertex.position[2] = position.GetZ();
			key.vertex.normal[0] = normal.GetX();
			key.vertex.normal[1] = normal.GetY();
			key.vertex.normal[2] = normal.GetZ();
			if (mesh.HasFaceVertexTexCoord(faceVertex, 0))
			{
				const MeshTexCoord2f uv{ mesh.GetFaceVertexTexCoord(faceVertex, 0) };
				key.vertex.uv[0] = uv.u;
				key.vertex.uv[1] = uv.v;
			}
			else
			{
				key.vertex.uv[0] = 0.0f;
				key.vertex.uv[1] = 0.0f;
			}
			// point 単位のウェイト(範囲外 = ウェイト未指定の点。全 0 ではなく joint0 全振りにして
			// 「暗黙の bind 位置固定」を避ける — cook 側の validation が警告を出す前提)。
			if (point.GetValue() < pointWeights.size())
			{
				key.weight = pointWeights[point.GetValue()];
			}
			else
			{
				key.weight = SkinWeight{ .joints = { 0, 0, 0, 0 }, .weights = { 65535, 0, 0, 0 } };
			}

			const auto [it, inserted]{ uniqueVertices.try_emplace(key, static_cast<uint32_t>(base.vertices.size())) };
			if (inserted)
			{
				base.vertices.push_back(key.vertex);
				out.weights.push_back(key.weight);
			}
			remap[i] = it->second;

			minX = position.GetX() < minX ? position.GetX() : minX;
			minY = position.GetY() < minY ? position.GetY() : minY;
			minZ = position.GetZ() < minZ ? position.GetZ() : minZ;
			maxX = position.GetX() > maxX ? position.GetX() : maxX;
			maxY = position.GetY() > maxY ? position.GetY() : maxY;
			maxZ = position.GetZ() > maxZ ? position.GetZ() : maxZ;
		}

		// polygon group → submesh(RenderMesh.cpp の BuildRenderMesh と同一規則)。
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
			base.subMeshes.push_back(StaticMeshSubMesh{
				.firstIndex = static_cast<uint32_t>(base.indices.size()),
				.indexCount = static_cast<uint32_t>(groupIndices.size()),
				.materialSlot = group,
			});
			base.indices.insert(base.indices.end(), groupIndices.begin(), groupIndices.end());
		}

		if (faceVertexCount > 0)
		{
			base.boundsMin = Vector3f{ minX, minY, minZ };
			base.boundsMax = Vector3f{ maxX, maxY, maxZ };
		}
		return out;
	}

	//==================================================================
	// Skeleton
	//==================================================================

	bool WriteSkeletonAssetFile(const char8_t* path, const Guid& assetGuid, const SkeletonData& skeleton)
	{
		// 不変量: 親→子順(親 index < 自 index)。ランタイム合成が 1 パスで済む前提を書き込み時に検査。
		std::vector<SkeletonJointProduct> joints{};
		joints.reserve(skeleton.joints.size());
		std::u8string names{};
		for (size_t i = 0; i < skeleton.joints.size(); ++i)
		{
			const SkeletonJointData& joint{ skeleton.joints[i] };
			ZEN_EXPECTS(joint.parentIndex < static_cast<int32_t>(i));
			SkeletonJointProduct product{};
			product.pathHash = joint.pathHash;
			product.parentIndex = joint.parentIndex;
			product.translationX = joint.bindTranslation.GetX();
			product.translationY = joint.bindTranslation.GetY();
			product.translationZ = joint.bindTranslation.GetZ();
			product.rotationX = joint.bindRotation.GetX();
			product.rotationY = joint.bindRotation.GetY();
			product.rotationZ = joint.bindRotation.GetZ();
			product.rotationW = joint.bindRotation.GetW();
			product.scaleX = joint.bindScale.GetX();
			product.scaleY = joint.bindScale.GetY();
			product.scaleZ = joint.bindScale.GetZ();
			joints.push_back(product);

			if (i > 0)
			{
				names.push_back(u8'\n');
			}
			names.append(joint.name.ToView().GetData(), joint.name.ToView().Len());
		}

		ProductBlobBuilder<SkeletonProduct> builder{};
		{
			SkeletonProduct& product{ builder.Root() };
			product.jointCount = static_cast<uint32_t>(joints.size());
			product.joints = builder.Append(Span<const SkeletonJointProduct>{ joints.data(), joints.size() });
			product.jointNames = builder.AppendString(std::u8string_view{ names });
		}
		const std::vector<std::byte> payloadBytes{ builder.Finish() };

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = kSkeletonAssetTypeId;
		header.schemaVersion = ProductTraits<SkeletonProduct>::kVersion;
		return SaveAssetFile(path, header,
			Span<const std::byte>{ payloadBytes.data(), payloadBytes.size() },
			Span<const Span<const std::byte>>{});
	}

	bool ReadSkeletonAssetFile(const char8_t* path, SkeletonData& outSkeleton)
	{
		std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
		std::vector<std::byte> payload{};
		if (!header || !ReadAssetPayload(path, *header, payload))
		{
			outSkeleton = SkeletonData{};
			return false;
		}
		return ReadSkeletonAsset(*header, Span<const std::byte>{ payload.data(), payload.size() }, outSkeleton);
	}

	bool ReadSkeletonAsset(
		const AssetFileHeader& header, const Span<const std::byte> payload, SkeletonData& outSkeleton)
	{
		outSkeleton = SkeletonData{};
		if (header.assetTypeId != kSkeletonAssetTypeId)
		{
			return false;
		}
		// Skeleton は全コピー読み(joints/名前を outSkeleton が所有)なので payload の寿命は本関数内で足りる。
		const std::optional<ProductBlobView> view{ ProductBlobView::Open<SkeletonProduct>(
			payload, ProductTraits<SkeletonProduct>::kVersion) };
		if (!view)
		{
			return false;
		}
		const SkeletonProduct& product{ view->Root<SkeletonProduct>() };
		const Span<const SkeletonJointProduct> joints{ view->Resolve(product.joints) };
		if (joints.size() != product.jointCount)
		{
			return false;
		}
		const std::u8string_view names{ view->Resolve(product.jointNames) };

		outSkeleton.joints.reserve(joints.size());
		size_t nameBegin{ 0 };
		for (size_t i = 0; i < joints.size(); ++i)
		{
			const SkeletonJointProduct& joint{ joints[i] };
			size_t nameEnd{ names.find(u8'\n', nameBegin) };
			if (nameEnd == std::u8string_view::npos)
			{
				nameEnd = names.size();
			}
			SkeletonJointData data{};
			data.pathHash = joint.pathHash;
			data.parentIndex = joint.parentIndex;
			data.bindTranslation = Vector3f{ joint.translationX, joint.translationY, joint.translationZ };
			data.bindRotation = Quaternion{ joint.rotationX, joint.rotationY, joint.rotationZ, joint.rotationW };
			data.bindScale = Vector3f{ joint.scaleX, joint.scaleY, joint.scaleZ };
			data.name = String{ names.data() + nameBegin, nameEnd - nameBegin };
			outSkeleton.joints.push_back(std::move(data));
			nameBegin = nameEnd < names.size() ? nameEnd + 1 : names.size();
		}
		return true;
	}

	//==================================================================
	// SkinnedMesh
	//==================================================================

	bool WriteSkinnedMeshAssetFile(const char8_t* path, const Guid& assetGuid, const SkinnedRenderMeshData& mesh)
	{
		ZEN_EXPECTS(mesh.weights.size() == mesh.base.vertices.size());
		ZEN_EXPECTS(mesh.inverseBind.size() == mesh.skinJointPathHashes.size() * 12);
		ZEN_EXPECTS(mesh.jointBounds.size() == mesh.skinJointPathHashes.size());

		ProductBlobBuilder<SkinnedMeshProduct> builder{};
		{
			const RenderMeshData& base{ mesh.base };
			SkinnedMeshProduct& product{ builder.Root() };
			product.vertexCount = static_cast<uint32_t>(base.vertices.size());
			product.indexCount = static_cast<uint32_t>(base.indices.size());
			product.vertexStride = static_cast<uint32_t>(sizeof(StaticMeshVertex));
			product.boundsMinX = base.boundsMin.GetX();
			product.boundsMinY = base.boundsMin.GetY();
			product.boundsMinZ = base.boundsMin.GetZ();
			product.boundsMaxX = base.boundsMax.GetX();
			product.boundsMaxY = base.boundsMax.GetY();
			product.boundsMaxZ = base.boundsMax.GetZ();
			product.subMeshes = builder.Append(
				Span<const StaticMeshSubMesh>{ base.subMeshes.data(), base.subMeshes.size() });
			product.meshletLods = builder.Append(
				Span<const StaticMeshMeshletLod>{ base.meshletLods.data(), base.meshletLods.size() });
			product.meshletCount = static_cast<uint32_t>(base.meshlets.size());
			product.meshletVertexCount = static_cast<uint32_t>(base.meshletVertices.size());
			product.meshletTriangleCount = static_cast<uint32_t>(base.meshletTriangles.size());
			product.meshletCullInfoCount = static_cast<uint32_t>(base.meshletCullInfo.size());
			product.vertexChunk = 0;
			product.indexChunk = 1;
			product.meshletChunk = 2;
			product.meshletVertexChunk = 3;
			product.meshletTriangleChunk = 4;
			product.meshletCullInfoChunk = 5;

			product.skeletonGuid = mesh.skeletonGuid;
			product.skinJointCount = static_cast<uint32_t>(mesh.skinJointPathHashes.size());
			product.skinJointPathHashes = builder.Append(
				Span<const uint64_t>{ mesh.skinJointPathHashes.data(), mesh.skinJointPathHashes.size() });
			product.inverseBind = builder.Append(
				Span<const float>{ mesh.inverseBind.data(), mesh.inverseBind.size() });
			product.jointBounds = builder.Append(
				Span<const float>{ mesh.jointBounds.data(), mesh.jointBounds.size() });
			product.quantBoundsMinX = mesh.quantBoundsMin.GetX();
			product.quantBoundsMinY = mesh.quantBoundsMin.GetY();
			product.quantBoundsMinZ = mesh.quantBoundsMin.GetZ();
			product.quantBoundsMaxX = mesh.quantBoundsMax.GetX();
			product.quantBoundsMaxY = mesh.quantBoundsMax.GetY();
			product.quantBoundsMaxZ = mesh.quantBoundsMax.GetZ();
			product.skinWeightChunk = 6;
			product.defaultMaterials = builder.Append(
				Span<const Guid>{ mesh.base.defaultMaterials.data(), mesh.base.defaultMaterials.size() });
			product.meshletInfluenceJointChunk = 0; // v1 = 無し
		}
		const std::vector<std::byte> payloadBytes{ builder.Finish() };
		const RenderMeshData& base{ mesh.base };
		const Span<const std::byte> bulks[7]{
			{ reinterpret_cast<const std::byte*>(base.vertices.data()), base.vertices.size() * sizeof(StaticMeshVertex) },
			{ reinterpret_cast<const std::byte*>(base.indices.data()), base.indices.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(base.meshlets.data()), base.meshlets.size() * sizeof(StaticMeshMeshlet) },
			{ reinterpret_cast<const std::byte*>(base.meshletVertices.data()), base.meshletVertices.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(base.meshletTriangles.data()), base.meshletTriangles.size() * sizeof(uint32_t) },
			{ reinterpret_cast<const std::byte*>(base.meshletCullInfo.data()), base.meshletCullInfo.size() * sizeof(MeshletCullInfo) },
			{ reinterpret_cast<const std::byte*>(mesh.weights.data()), mesh.weights.size() * sizeof(SkinWeight) },
		};

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = kSkinnedMeshAssetTypeId;
		header.schemaVersion = ProductTraits<SkinnedMeshProduct>::kVersion;
		return SaveAssetFile(path, header,
			Span<const std::byte>{ payloadBytes.data(), payloadBytes.size() },
			Span<const Span<const std::byte>>{ bulks, 7 });
	}

	namespace
	{
		// 検証と view 構築の一本化(payloadBlob は outMesh が所有済み前提。読み・検証の真実はここ 1 本)。
		[[nodiscard]] bool OpenSkinnedMeshPayload(
			const AssetFileHeader& header, const char8_t* path, LoadedSkinnedRenderMesh& outMesh)
		{
			const std::optional<ProductBlobView> blob{ ProductBlobView::Open<SkinnedMeshProduct>(
				Span<const std::byte>{ outMesh.payloadBlob.data(), outMesh.payloadBlob.size() },
				ProductTraits<SkinnedMeshProduct>::kVersion) };
			if (!blob)
			{
				return false;
			}
			const SkinnedMeshProduct& product{ blob->Root<SkinnedMeshProduct>() };
			if (product.vertexStride != sizeof(StaticMeshVertex))
			{
				return false;
			}
			SkinnedRenderMeshView& view{ outMesh.view };
			RenderMeshView& base{ view.base };
			base.boundsMin = Vector3f{ product.boundsMinX, product.boundsMinY, product.boundsMinZ };
			base.boundsMax = Vector3f{ product.boundsMaxX, product.boundsMaxY, product.boundsMaxZ };
			// メタ span は payload blob 内を直接指す(payloadBlob は out が保持=view より長生き)。
			base.subMeshes = blob->Resolve(product.subMeshes);
			base.meshletLods = blob->Resolve(product.meshletLods);
			base.defaultMaterials = blob->Resolve(product.defaultMaterials);

			view.skeletonGuid = product.skeletonGuid;
			view.skinJointPathHashes = blob->Resolve(product.skinJointPathHashes);
			view.inverseBind = blob->Resolve(product.inverseBind);
			view.jointBounds = blob->Resolve(product.jointBounds);
			if (view.skinJointPathHashes.size() != product.skinJointCount
				|| view.inverseBind.size() != product.skinJointCount * 12ull
				|| view.jointBounds.size() != product.skinJointCount)
			{
				return false;
			}
			view.quantBoundsMin = Vector3f{ product.quantBoundsMinX, product.quantBoundsMinY, product.quantBoundsMinZ };
			view.quantBoundsMax = Vector3f{ product.quantBoundsMaxX, product.quantBoundsMaxY, product.quantBoundsMaxZ };

			if (!ReadSkinnedBulkSpan(path, header, product.vertexChunk, product.vertexCount, outMesh.bulk[0], base.vertices)
				|| !ReadSkinnedBulkSpan(path, header, product.indexChunk, product.indexCount, outMesh.bulk[1], base.indices)
				|| !ReadSkinnedBulkSpan(path, header, product.meshletChunk, product.meshletCount, outMesh.bulk[2], base.meshlets)
				|| !ReadSkinnedBulkSpan(path, header, product.meshletVertexChunk, product.meshletVertexCount, outMesh.bulk[3], base.meshletVertices)
				|| !ReadSkinnedBulkSpan(path, header, product.meshletTriangleChunk, product.meshletTriangleCount, outMesh.bulk[4], base.meshletTriangles)
				|| !ReadSkinnedBulkSpan(path, header, product.meshletCullInfoChunk, product.meshletCullInfoCount, outMesh.bulk[5], base.meshletCullInfo)
				|| !ReadSkinnedBulkSpan(path, header, product.skinWeightChunk, product.vertexCount, outMesh.bulk[6], view.weights))
			{
				return false;
			}
			return true;
		}
	}

	bool ReadSkinnedMeshAsset(
		const AssetFileHeader& header, const Span<const std::byte> payload, const char8_t* path,
		LoadedSkinnedRenderMesh& outMesh)
	{
		outMesh = LoadedSkinnedRenderMesh{};
		if (header.assetTypeId != kSkinnedMeshAssetTypeId)
		{
			return false;
		}
		// payload は呼び出し側の一時(ResourceManager が Serialize 後に解放)なので所有コピーする。
		outMesh.payloadBlob.assign(payload.begin(), payload.end());
		return OpenSkinnedMeshPayload(header, path, outMesh);
	}

	bool ReadSkinnedMeshAssetFile(const char8_t* path, LoadedSkinnedRenderMesh& outMesh)
	{
		outMesh = LoadedSkinnedRenderMesh{};
		std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
		if (!header || header->assetTypeId != kSkinnedMeshAssetTypeId)
		{
			return false;
		}
		if (!ReadAssetPayload(path, *header, outMesh.payloadBlob))
		{
			return false;
		}
		return OpenSkinnedMeshPayload(*header, path, outMesh);
	}

	bool ReadSkinnedMeshAssetFile(const char8_t* path, SkinnedRenderMeshData& outMesh)
	{
		// view 読みの上のコピー実装(読み・検証の真実は 1 本に保つ)。cook/テスト用。
		outMesh = SkinnedRenderMeshData{};
		LoadedSkinnedRenderMesh loaded{};
		if (!ReadSkinnedMeshAssetFile(path, loaded))
		{
			return false;
		}
		const SkinnedRenderMeshView& view{ loaded.view };
		RenderMeshData& base{ outMesh.base };
		base.vertices.assign(view.base.vertices.begin(), view.base.vertices.end());
		base.indices.assign(view.base.indices.begin(), view.base.indices.end());
		base.subMeshes.assign(view.base.subMeshes.begin(), view.base.subMeshes.end());
		base.boundsMin = view.base.boundsMin;
		base.boundsMax = view.base.boundsMax;
		base.meshlets.assign(view.base.meshlets.begin(), view.base.meshlets.end());
		base.meshletVertices.assign(view.base.meshletVertices.begin(), view.base.meshletVertices.end());
		base.meshletTriangles.assign(view.base.meshletTriangles.begin(), view.base.meshletTriangles.end());
		base.meshletLods.assign(view.base.meshletLods.begin(), view.base.meshletLods.end());
		base.meshletCullInfo.assign(view.base.meshletCullInfo.begin(), view.base.meshletCullInfo.end());
		base.defaultMaterials.assign(view.base.defaultMaterials.begin(), view.base.defaultMaterials.end());
		outMesh.weights.assign(view.weights.begin(), view.weights.end());
		outMesh.skeletonGuid = view.skeletonGuid;
		outMesh.skinJointPathHashes.assign(view.skinJointPathHashes.begin(), view.skinJointPathHashes.end());
		outMesh.inverseBind.assign(view.inverseBind.begin(), view.inverseBind.end());
		outMesh.jointBounds.assign(view.jointBounds.begin(), view.jointBounds.end());
		outMesh.quantBoundsMin = view.quantBoundsMin;
		outMesh.quantBoundsMax = view.quantBoundsMax;
		return true;
	}

	//==================================================================
	// AnimClip
	//==================================================================

	bool WriteAnimClipAssetFile(const char8_t* path, const Guid& assetGuid, const AnimClipData& clip)
	{
		const size_t samples{ static_cast<size_t>(clip.frameCount) * clip.jointPathHashes.size() };
		ZEN_EXPECTS(clip.rotations.size() == samples * 4);
		ZEN_EXPECTS(clip.translations.size() == samples * 3);
		ZEN_EXPECTS(clip.scales.size() == samples);
		ZEN_EXPECTS(clip.rootMotion.empty() || clip.rootMotion.size() == clip.frameCount);

		ProductBlobBuilder<AnimClipProduct> builder{};
		{
			AnimClipProduct& product{ builder.Root() };
			product.jointCount = static_cast<uint32_t>(clip.jointPathHashes.size());
			product.frameCount = clip.frameCount;
			product.frameRate = clip.frameRate;
			product.duration = clip.duration;
			product.jointPathHashes = builder.Append(
				Span<const uint64_t>{ clip.jointPathHashes.data(), clip.jointPathHashes.size() });
			product.rootMotion = builder.Append(
				Span<const AnimRootMotionKey>{ clip.rootMotion.data(), clip.rootMotion.size() });
			product.averageLinearVelocity = clip.averageLinearVelocity;
			product.rotationChunk = 0;
			product.translationChunk = 1;
			product.scaleChunk = 2;
		}
		const std::vector<std::byte> payloadBytes{ builder.Finish() };
		const Span<const std::byte> bulks[3]{
			{ reinterpret_cast<const std::byte*>(clip.rotations.data()), clip.rotations.size() * sizeof(float) },
			{ reinterpret_cast<const std::byte*>(clip.translations.data()), clip.translations.size() * sizeof(float) },
			{ reinterpret_cast<const std::byte*>(clip.scales.data()), clip.scales.size() * sizeof(float) },
		};

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = kAnimClipAssetTypeId;
		header.schemaVersion = ProductTraits<AnimClipProduct>::kVersion;
		return SaveAssetFile(path, header,
			Span<const std::byte>{ payloadBytes.data(), payloadBytes.size() },
			Span<const Span<const std::byte>>{ bulks, 3 });
	}

	bool ReadAnimClipAssetFile(const char8_t* path, AnimClipData& outClip)
	{
		std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
		std::vector<std::byte> payload{};
		if (!header || !ReadAssetPayload(path, *header, payload))
		{
			outClip = AnimClipData{};
			return false;
		}
		return ReadAnimClipAsset(*header, Span<const std::byte>{ payload.data(), payload.size() }, path, outClip);
	}

	bool ReadAnimClipAsset(
		const AssetFileHeader& header, const Span<const std::byte> payload, const char8_t* path,
		AnimClipData& outClip)
	{
		outClip = AnimClipData{};
		if (header.assetTypeId != kAnimClipAssetTypeId)
		{
			return false;
		}
		// メタは全コピー読み(outClip が所有)なので payload の寿命は本関数内で足りる。bulk は path から。
		const std::optional<ProductBlobView> view{ ProductBlobView::Open<AnimClipProduct>(
			payload, ProductTraits<AnimClipProduct>::kVersion) };
		if (!view)
		{
			return false;
		}
		const AnimClipProduct& product{ view->Root<AnimClipProduct>() };
		if (product.frameCount == 0)
		{
			return false;
		}
		outClip.frameRate = product.frameRate;
		outClip.frameCount = product.frameCount;
		outClip.duration = product.duration;
		const Span<const uint64_t> pathHashes{ view->Resolve(product.jointPathHashes) };
		outClip.jointPathHashes.assign(pathHashes.begin(), pathHashes.end());
		if (outClip.jointPathHashes.size() != product.jointCount)
		{
			return false;
		}
		const Span<const AnimRootMotionKey> rootMotion{ view->Resolve(product.rootMotion) };
		outClip.rootMotion.assign(rootMotion.begin(), rootMotion.end());
		outClip.averageLinearVelocity = product.averageLinearVelocity;

		const uint32_t samples{ product.frameCount * product.jointCount };
		if (!ReadSkinnedBulkArray(path, header, product.rotationChunk, samples * 4, outClip.rotations)
			|| !ReadSkinnedBulkArray(path, header, product.translationChunk, samples * 3, outClip.translations)
			|| !ReadSkinnedBulkArray(path, header, product.scaleChunk, samples, outClip.scales))
		{
			return false;
		}
		return true;
	}
}
