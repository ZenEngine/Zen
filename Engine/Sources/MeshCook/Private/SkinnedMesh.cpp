#include "ZnMeshCook/RenderMesh.h"
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnMeshCook/MeshCook.products.generated.h>
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshElements.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace zen
{
	namespace
	{
		/** 溶接キー = 頂点属性 48B + スキンウェイト 16B(64B 連続・パディング無し)。
		* tangent はスキンドでは未生成(全 0 = 接線なし)= キー的には中立。 */
		struct SkinnedWeldKey final
		{
			StaticMeshVertex vertex;
			SkinWeight weight;
		};
		static_assert(sizeof(SkinnedWeldKey) == 64);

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

		/** クラスタの材質(単一材質の slot・多材質の範囲表)の検査(MeshletMultiMaterialClusters.md F4-2。外れたら stderr に理由を出して false)。 */
		[[nodiscard]] bool ValidateSkinnedMeshletMaterials(const char8_t* path, const RenderMeshView& view)
		{
			uint32_t maxSlot{ 0 };
			for (const StaticMeshSubMesh& subMesh : view.subMeshes)
			{
				maxSlot = std::max(maxSlot, subMesh.materialSlot);
			}
			std::string error{};
			if (ValidateMeshletMaterialTables(view.meshlets, view.meshletTriangles, 0, maxSlot, &error))
			{
				return true;
			}
			std::string message{ "ReadSkinnedMeshAsset: " };
			message += reinterpret_cast<const char*>(path != nullptr ? path : u8"");
			message += ": " + error + "\n";
			PlatformMisc::WriteToStdErr(reinterpret_cast<const char8_t*>(message.c_str()));
			return false;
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

	SkinWeight QuantizeSkinWeight(const MeshPointSkinWeights& weights)
	{
		SkinWeight out{};
		if (weights.influenceCount == 0)
		{
			out.joints[0] = 0;
			out.weights[0] = 65535;
			return out;
		}
		// 同一 joint の重複を合算してから、ウェイト降順で上位 4 を選ぶ。
		std::pair<uint16_t, double> merged[kMaxMeshSkinInfluences]{};
		uint32_t mergedCount{ 0 };
		const uint32_t count{ weights.influenceCount < kMaxMeshSkinInfluences ? weights.influenceCount : kMaxMeshSkinInfluences };
		for (uint32_t i = 0; i < count; ++i)
		{
			const uint16_t joint{ weights.joints[i] };
			const double w{ weights.weights[i] > 0.0f ? static_cast<double>(weights.weights[i]) : 0.0 };
			bool found{ false };
			for (uint32_t m = 0; m < mergedCount; ++m)
			{
				if (merged[m].first == joint) { merged[m].second += w; found = true; break; }
			}
			if (!found) { merged[mergedCount++] = { joint, w }; }
		}
		std::sort(merged, merged + mergedCount,
			[](const auto& a, const auto& b) { return a.second > b.second; });
		const uint32_t influenceCount{ mergedCount < 4 ? mergedCount : 4u };
		double total{ 0.0 };
		for (uint32_t i = 0; i < influenceCount; ++i) { total += merged[i].second; }
		if (total <= 0.0)
		{
			out.joints[0] = merged[0].first;
			out.weights[0] = 65535;
			return out;
		}
		uint32_t assigned{ 0 };
		for (uint32_t i = 0; i < influenceCount; ++i)
		{
			out.joints[i] = merged[i].first;
			const uint16_t quantized{ static_cast<uint16_t>(merged[i].second / total * 65535.0 + 0.5) };
			out.weights[i] = quantized;
			assigned += quantized;
		}
		// 丸め誤差を最大ウェイト(先頭)に足し引きして Σ=65535 を厳守する。
		out.weights[0] = static_cast<uint16_t>(out.weights[0] + (65535 - static_cast<int32_t>(assigned)));
		return out;
	}

	SkinnedRenderMeshData BuildSkinnedRenderMesh(const MeshDescriptor& mesh, std::vector<MeshValidationIssue>* outIssues)
	{
		ZEN_EXPECTS(mesh.HasSkin());
		SkinnedRenderMeshData out{};
		RenderMeshData& base{ out.base };

		// SkinBinding(pathHash / inverseBind)は descriptor の skin joint 列をそのまま写す。
		const Span<const MeshSkinJoint> skinJoints{ mesh.GetSkinJoints() };
		out.skinJointPathHashes.reserve(skinJoints.size());
		out.inverseBind.reserve(skinJoints.size() * 12);
		for (const MeshSkinJoint& joint : skinJoints)
		{
			out.skinJointPathHashes.push_back(joint.pathHash);
			out.inverseBind.insert(out.inverseBind.end(), joint.inverseBind.begin(), joint.inverseBind.end());
		}

		// point ごとの量子化ウェイト(溶接キー用)と jointBounds(選別前の全影響で保守的に測る)。
		const uint32_t pointCount{ static_cast<uint32_t>(mesh.GetPointCount()) };
		std::vector<SkinWeight> pointWeights(pointCount);
		out.jointBounds.assign(skinJoints.size(), 0.0f);
		const auto expandJointBound{ [&](const uint16_t joint, const Vector3f& position)
		{
			if (joint >= skinJoints.size()) { return; } // Validate がエラーにする範囲外 joint
			const float* m{ skinJoints[joint].inverseBind.data() };
			const float x{ m[0] * position.GetX() + m[1] * position.GetY() + m[2] * position.GetZ() + m[3] };
			const float y{ m[4] * position.GetX() + m[5] * position.GetY() + m[6] * position.GetZ() + m[7] };
			const float z{ m[8] * position.GetX() + m[9] * position.GetY() + m[10] * position.GetZ() + m[11] };
			const float distance{ std::sqrt(x * x + y * y + z * z) };
			float& bound{ out.jointBounds[joint] };
			bound = distance > bound ? distance : bound;
		} };
		for (uint32_t p = 0; p < pointCount; ++p)
		{
			const MeshPointId point{ p };
			const Vector3f& position{ mesh.GetPointPosition(point) };
			if (mesh.HasPointSkinWeights(point))
			{
				const MeshPointSkinWeights& weights{ mesh.GetPointSkinWeights(point) };
				pointWeights[p] = QuantizeSkinWeight(weights);
				for (uint32_t i = 0; i < weights.influenceCount && i < kMaxMeshSkinInfluences; ++i)
				{
					if (weights.weights[i] > 0.0f) { expandJointBound(weights.joints[i], position); }
				}
			}
			else
			{
				// 未指定 point は joint 0 全振り(Validate が MissingSkinWeight 警告を出す前提)。
				pointWeights[p] = SkinWeight{ .joints = { 0, 0, 0, 0 }, .weights = { 65535, 0, 0, 0 } };
				expandJointBound(0, position);
			}
		}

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
			key.weight = pointWeights[point.GetValue()];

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

		// polygon group → submesh(RenderMesh.cpp の BuildRenderMesh と同一規則)。三角形化も同じ
		// 正典三角形化(BuildTriangles = earcut)を消費する = static/skinned で index が食い違わない。
		const uint32_t groupCount{ static_cast<uint32_t>(mesh.GetPolygonGroupCount()) };
		std::vector<std::vector<uint32_t>> indicesByGroup(static_cast<size_t>(groupCount) + 1);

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
		for (const MeshTriangle& triangle : triangles)
		{
			const MeshPolygon& polygon{ mesh.GetPolygon(triangle.sourcePolygon) };
			const uint32_t group{ polygon.polygonGroup.IsValid() ? polygon.polygonGroup.GetValue() : groupCount };
			std::vector<uint32_t>& indices{ indicesByGroup[group] };
			indices.push_back(remap[triangle.faceVertex0.GetValue()]);
			indices.push_back(remap[triangle.faceVertex1.GetValue()]);
			indices.push_back(remap[triangle.faceVertex2.GetValue()]);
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
		header.assetTypeId = AssetTypeIds::kSkeleton;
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
		if (header.assetTypeId != AssetTypeIds::kSkeleton)
		{
			return false;
		}
		// Skeleton は全コピー読み(joints/名前を outSkeleton が所有)なので payload の寿命は本関数内で足りる。
		const std::optional<ProductView<SkeletonProduct>> view{
			ProductView<SkeletonProduct>::Open(payload) };
		if (!view)
		{
			return false;
		}
		const SkeletonProduct& product{ view->Root() };
		Span<const SkeletonJointProduct> joints{};
		std::u8string_view names{};
		if (!ResolveInto(*view, product.joints, joints)
			|| !ResolveInto(*view, product.jointNames, names)
			|| joints.size() != product.jointCount)
		{
			return false;
		}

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

	bool WriteSkinnedMeshAssetFile(const char8_t* path, const Guid& assetGuid,
		const SkinnedRenderMeshData& mesh, const Span<const SkinnedRenderMeshData> additionalLods)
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
			product.boundsMin = base.boundsMin;
			product.boundsMax = base.boundsMax;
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

			// 離散 LOD テーブル(LOD1..)。チャンクは LOD0 の 7 本の後ろへ 7 本/LOD。可変長データ
			// (palette/subMeshes/meshletLods)は連結 span(lod*)へ集約し、エントリは offset/count のみ
			// (ZPRB の span 要素はネスト span 不可)。screenSize は等比 0.5^i の自動値(LOD1=0.5 ...)。
			std::vector<SkinnedMeshLodProduct> lodTable{};
			std::vector<uint64_t> lodPathHashes{};
			std::vector<float> lodInverseBind{};
			std::vector<float> lodJointBounds{};
			std::vector<StaticMeshSubMesh> lodSubMeshes{};
			std::vector<StaticMeshMeshletLod> lodMeshletLods{};
			lodTable.reserve(additionalLods.size());
			for (size_t lodIndex = 0; lodIndex < additionalLods.size(); ++lodIndex)
			{
				const SkinnedRenderMeshData& lod{ additionalLods[lodIndex] };
				ZEN_EXPECTS(lod.weights.size() == lod.base.vertices.size());
				ZEN_EXPECTS(lod.inverseBind.size() == lod.skinJointPathHashes.size() * 12);
				ZEN_EXPECTS(lod.jointBounds.size() == lod.skinJointPathHashes.size());
				SkinnedMeshLodProduct entry{};
				entry.vertexCount = static_cast<uint32_t>(lod.base.vertices.size());
				entry.indexCount = static_cast<uint32_t>(lod.base.indices.size());
				entry.meshletCount = static_cast<uint32_t>(lod.base.meshlets.size());
				entry.meshletVertexCount = static_cast<uint32_t>(lod.base.meshletVertices.size());
				entry.meshletTriangleCount = static_cast<uint32_t>(lod.base.meshletTriangles.size());
				entry.meshletCullInfoCount = static_cast<uint32_t>(lod.base.meshletCullInfo.size());
				const uint32_t chunkBase{ static_cast<uint32_t>(7 + lodIndex * 7) };
				entry.vertexChunk = chunkBase + 0;
				entry.indexChunk = chunkBase + 1;
				entry.meshletChunk = chunkBase + 2;
				entry.meshletVertexChunk = chunkBase + 3;
				entry.meshletTriangleChunk = chunkBase + 4;
				entry.meshletCullInfoChunk = chunkBase + 5;
				entry.skinWeightChunk = chunkBase + 6;
				entry.skinJointCount = static_cast<uint32_t>(lod.skinJointPathHashes.size());
				entry.skinJointOffset = static_cast<uint32_t>(lodPathHashes.size());
				entry.subMeshCount = static_cast<uint32_t>(lod.base.subMeshes.size());
				entry.subMeshOffset = static_cast<uint32_t>(lodSubMeshes.size());
				entry.meshletLodCount = static_cast<uint32_t>(lod.base.meshletLods.size());
				entry.meshletLodOffset = static_cast<uint32_t>(lodMeshletLods.size());
				entry.screenSize = std::pow(0.5f, static_cast<float>(lodIndex + 1));
				lodTable.push_back(entry);

				lodPathHashes.insert(lodPathHashes.end(),
					lod.skinJointPathHashes.begin(), lod.skinJointPathHashes.end());
				lodInverseBind.insert(lodInverseBind.end(), lod.inverseBind.begin(), lod.inverseBind.end());
				lodJointBounds.insert(lodJointBounds.end(), lod.jointBounds.begin(), lod.jointBounds.end());
				lodSubMeshes.insert(lodSubMeshes.end(), lod.base.subMeshes.begin(), lod.base.subMeshes.end());
				lodMeshletLods.insert(lodMeshletLods.end(),
					lod.base.meshletLods.begin(), lod.base.meshletLods.end());
			}
			product.lods = builder.Append(
				Span<const SkinnedMeshLodProduct>{ lodTable.data(), lodTable.size() });
			product.lodSkinJointPathHashes = builder.Append(
				Span<const uint64_t>{ lodPathHashes.data(), lodPathHashes.size() });
			product.lodInverseBind = builder.Append(
				Span<const float>{ lodInverseBind.data(), lodInverseBind.size() });
			product.lodJointBounds = builder.Append(
				Span<const float>{ lodJointBounds.data(), lodJointBounds.size() });
			product.lodSubMeshes = builder.Append(
				Span<const StaticMeshSubMesh>{ lodSubMeshes.data(), lodSubMeshes.size() });
			product.lodMeshletLods = builder.Append(
				Span<const StaticMeshMeshletLod>{ lodMeshletLods.data(), lodMeshletLods.size() });
		}
		const std::vector<std::byte> payloadBytes{ builder.Finish() };

		// bulk 列 = LOD0 の 7 本 + LOD ごとの 7 本(product の chunk 添字と同順)。
		std::vector<Span<const std::byte>> bulks{};
		bulks.reserve(7 + additionalLods.size() * 7);
		const auto appendMeshBulks = [&bulks](const SkinnedRenderMeshData& source)
		{
			const RenderMeshData& base{ source.base };
			bulks.push_back({ reinterpret_cast<const std::byte*>(base.vertices.data()), base.vertices.size() * sizeof(StaticMeshVertex) });
			bulks.push_back({ reinterpret_cast<const std::byte*>(base.indices.data()), base.indices.size() * sizeof(uint32_t) });
			bulks.push_back({ reinterpret_cast<const std::byte*>(base.meshlets.data()), base.meshlets.size() * sizeof(StaticMeshMeshlet) });
			bulks.push_back({ reinterpret_cast<const std::byte*>(base.meshletVertices.data()), base.meshletVertices.size() * sizeof(uint32_t) });
			bulks.push_back({ reinterpret_cast<const std::byte*>(base.meshletTriangles.data()), base.meshletTriangles.size() * sizeof(uint32_t) });
			bulks.push_back({ reinterpret_cast<const std::byte*>(base.meshletCullInfo.data()), base.meshletCullInfo.size() * sizeof(MeshletCullInfo) });
			bulks.push_back({ reinterpret_cast<const std::byte*>(source.weights.data()), source.weights.size() * sizeof(SkinWeight) });
		};
		appendMeshBulks(mesh);
		for (const SkinnedRenderMeshData& lod : additionalLods)
		{
			appendMeshBulks(lod);
		}

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = AssetTypeIds::kSkinnedMesh;
		header.schemaVersion = ProductTraits<SkinnedMeshProduct>::kVersion;
		return SaveAssetFile(path, header,
			Span<const std::byte>{ payloadBytes.data(), payloadBytes.size() },
			Span<const Span<const std::byte>>{ bulks.data(), bulks.size() });
	}

	namespace
	{
		// 検証と view 構築の一本化(payloadBlob は outMesh が所有済み前提。読み・検証の真実はここ 1 本)。
		[[nodiscard]] bool OpenSkinnedMeshPayload(
			const AssetFileHeader& header, const char8_t* path, LoadedSkinnedRenderMesh& outMesh)
		{
			const std::optional<ProductView<SkinnedMeshProduct>> blob{
				ProductView<SkinnedMeshProduct>::Open(outMesh.payloadBlob.Bytes()) };
			if (!blob)
			{
				return false;
			}
			const SkinnedMeshProduct& product{ blob->Root() };
			if (product.vertexStride != sizeof(StaticMeshVertex))
			{
				return false;
			}
			SkinnedRenderMeshView& view{ outMesh.view };
			RenderMeshView& base{ view.base };
			base.boundsMin = product.boundsMin;
			base.boundsMax = product.boundsMax;
			// メタ span は payload blob 内を直接指す(payloadBlob は out が保持=view より長生き)。
			// 破損参照は空にせずロード失敗にする(fail-loud)。
			if (!ResolveInto(*blob, product.subMeshes, base.subMeshes)
				|| !ResolveInto(*blob, product.meshletLods, base.meshletLods)
				|| !ResolveInto(*blob, product.defaultMaterials, base.defaultMaterials))
			{
				return false;
			}

			view.skeletonGuid = product.skeletonGuid;
			if (!ResolveInto(*blob, product.skinJointPathHashes, view.skinJointPathHashes)
				|| !ResolveInto(*blob, product.inverseBind, view.inverseBind)
				|| !ResolveInto(*blob, product.jointBounds, view.jointBounds))
			{
				return false;
			}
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
				|| !ReadSkinnedBulkSpan(path, header, product.skinWeightChunk, product.vertexCount, outMesh.bulk[6], view.weights)
				|| !ValidateSkinnedMeshletMaterials(path, base))
			{
				return false;
			}

			// 離散 LOD(LOD1..。SkinnedMeshLod.md)。空 = 従来どおり LOD0 のみ。
			// 可変長データは root の連結 span を offset/count でスライスする(範囲は fail-loud 検証)。
			Span<const SkinnedMeshLodProduct> lodTable{};
			Span<const uint64_t> lodPathHashes{};
			Span<const float> lodInverseBind{};
			Span<const float> lodJointBounds{};
			Span<const StaticMeshSubMesh> lodSubMeshes{};
			Span<const StaticMeshMeshletLod> lodMeshletLodTable{};
			if (!ResolveInto(*blob, product.lods, lodTable)
				|| !ResolveInto(*blob, product.lodSkinJointPathHashes, lodPathHashes)
				|| !ResolveInto(*blob, product.lodInverseBind, lodInverseBind)
				|| !ResolveInto(*blob, product.lodJointBounds, lodJointBounds)
				|| !ResolveInto(*blob, product.lodSubMeshes, lodSubMeshes)
				|| !ResolveInto(*blob, product.lodMeshletLods, lodMeshletLodTable))
			{
				return false;
			}
			outMesh.lodBulk.resize(lodTable.size() * 7);
			outMesh.lods.reserve(lodTable.size());
			for (size_t lodIndex = 0; lodIndex < lodTable.size(); ++lodIndex)
			{
				const SkinnedMeshLodProduct& entry{ lodTable[lodIndex] };
				LoadedSkinnedMeshLod lod{};
				lod.screenSize = entry.screenSize;
				RenderMeshView& lodBase{ lod.view.base };
				// 全 LOD 共通のメタ(bounds/骨格/量子化 AABB/マテリアル)は root から引き継ぐ。
				lodBase.boundsMin = base.boundsMin;
				lodBase.boundsMax = base.boundsMax;
				lodBase.defaultMaterials = base.defaultMaterials;
				lod.view.skeletonGuid = view.skeletonGuid;
				lod.view.quantBoundsMin = view.quantBoundsMin;
				lod.view.quantBoundsMax = view.quantBoundsMax;
				// 連結 span のスライス(inverseBind は 12 float/joint)。範囲外 = 破損。
				if (static_cast<size_t>(entry.skinJointOffset) + entry.skinJointCount > lodPathHashes.size()
					|| static_cast<size_t>(entry.skinJointOffset) + entry.skinJointCount > lodJointBounds.size()
					|| (static_cast<size_t>(entry.skinJointOffset) + entry.skinJointCount) * 12ull > lodInverseBind.size()
					|| static_cast<size_t>(entry.subMeshOffset) + entry.subMeshCount > lodSubMeshes.size()
					|| static_cast<size_t>(entry.meshletLodOffset) + entry.meshletLodCount > lodMeshletLodTable.size())
				{
					return false;
				}
				lod.view.skinJointPathHashes = Span<const uint64_t>{
					lodPathHashes.data() + entry.skinJointOffset, entry.skinJointCount };
				lod.view.inverseBind = Span<const float>{
					lodInverseBind.data() + static_cast<size_t>(entry.skinJointOffset) * 12,
					static_cast<size_t>(entry.skinJointCount) * 12 };
				lod.view.jointBounds = Span<const float>{
					lodJointBounds.data() + entry.skinJointOffset, entry.skinJointCount };
				lodBase.subMeshes = Span<const StaticMeshSubMesh>{
					lodSubMeshes.data() + entry.subMeshOffset, entry.subMeshCount };
				lodBase.meshletLods = Span<const StaticMeshMeshletLod>{
					lodMeshletLodTable.data() + entry.meshletLodOffset, entry.meshletLodCount };
				std::vector<std::byte>* lodStorage{ outMesh.lodBulk.data() + lodIndex * 7 };
				if (!ReadSkinnedBulkSpan(path, header, entry.vertexChunk, entry.vertexCount, lodStorage[0], lodBase.vertices)
					|| !ReadSkinnedBulkSpan(path, header, entry.indexChunk, entry.indexCount, lodStorage[1], lodBase.indices)
					|| !ReadSkinnedBulkSpan(path, header, entry.meshletChunk, entry.meshletCount, lodStorage[2], lodBase.meshlets)
					|| !ReadSkinnedBulkSpan(path, header, entry.meshletVertexChunk, entry.meshletVertexCount, lodStorage[3], lodBase.meshletVertices)
					|| !ReadSkinnedBulkSpan(path, header, entry.meshletTriangleChunk, entry.meshletTriangleCount, lodStorage[4], lodBase.meshletTriangles)
					|| !ReadSkinnedBulkSpan(path, header, entry.meshletCullInfoChunk, entry.meshletCullInfoCount, lodStorage[5], lodBase.meshletCullInfo)
					|| !ReadSkinnedBulkSpan(path, header, entry.skinWeightChunk, entry.vertexCount, lodStorage[6], lod.view.weights)
					|| !ValidateSkinnedMeshletMaterials(path, lodBase))
				{
					return false;
				}
				outMesh.lods.push_back(std::move(lod));
			}
			return true;
		}
	}

	bool ReadSkinnedMeshAsset(
		const AssetFileHeader& header, ProductStorage&& payload, const char8_t* path,
		LoadedSkinnedRenderMesh& outMesh)
	{
		outMesh = LoadedSkinnedRenderMesh{};
		if (header.assetTypeId != AssetTypeIds::kSkinnedMesh)
		{
			return false;
		}
		// payload の所有権をそのまま引き取る(コピー無し。view はこの blob 内を直接指す)。
		outMesh.payloadBlob = std::move(payload);
		return OpenSkinnedMeshPayload(header, path, outMesh);
	}

	bool ReadSkinnedMeshAssetFile(const char8_t* path, LoadedSkinnedRenderMesh& outMesh)
	{
		outMesh = LoadedSkinnedRenderMesh{};
		std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
		if (!header || header->assetTypeId != AssetTypeIds::kSkinnedMesh)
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
		[[maybe_unused]] const size_t samples{ static_cast<size_t>(clip.frameCount) * clip.jointPathHashes.size() }; // 検査だけに使う(Retail では検査が消える)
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
			product.markers = builder.Append(
				Span<const AnimClipMarker>{ clip.markers.data(), clip.markers.size() });
		}
		const std::vector<std::byte> payloadBytes{ builder.Finish() };
		const Span<const std::byte> bulks[3]{
			{ reinterpret_cast<const std::byte*>(clip.rotations.data()), clip.rotations.size() * sizeof(float) },
			{ reinterpret_cast<const std::byte*>(clip.translations.data()), clip.translations.size() * sizeof(float) },
			{ reinterpret_cast<const std::byte*>(clip.scales.data()), clip.scales.size() * sizeof(float) },
		};

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = AssetTypeIds::kAnimClip;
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
		if (header.assetTypeId != AssetTypeIds::kAnimClip)
		{
			return false;
		}
		// メタは全コピー読み(outClip が所有)なので payload の寿命は本関数内で足りる。bulk は path から。
		const std::optional<ProductView<AnimClipProduct>> view{
			ProductView<AnimClipProduct>::Open(payload) };
		if (!view)
		{
			return false;
		}
		const AnimClipProduct& product{ view->Root() };
		if (product.frameCount == 0)
		{
			return false;
		}
		outClip.frameRate = product.frameRate;
		outClip.frameCount = product.frameCount;
		outClip.duration = product.duration;
		Span<const uint64_t> pathHashes{};
		Span<const AnimRootMotionKey> rootMotion{};
		Span<const AnimClipMarker> markers{};
		if (!ResolveInto(*view, product.jointPathHashes, pathHashes)
			|| !ResolveInto(*view, product.rootMotion, rootMotion)
			|| !ResolveInto(*view, product.markers, markers)) // 旧 blob は field 欠落=空 span
		{
			return false;
		}
		outClip.jointPathHashes.assign(pathHashes.begin(), pathHashes.end());
		if (outClip.jointPathHashes.size() != product.jointCount)
		{
			return false;
		}
		outClip.rootMotion.assign(rootMotion.begin(), rootMotion.end());
		outClip.markers.assign(markers.begin(), markers.end());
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

	void BuildSkinnedMeshlets(SkinnedRenderMeshData& mesh, const MeshletBuildOptions& options)
	{
		MeshletBuildOptions skinned{ options };
		skinned.vertexUpdateFromLevel = 0; // 頂点を足すと weights(頂点と同じ index の並列配列)と数が合わなくなる
		skinned.attributeResolve = MeshletAttributeResolve::Off; // 同じ理由(取り直しも頂点を末尾へ足す。MeshletCookQuality.md §18)
		skinned.simplifier = MeshletSimplifier::Meshopt; // 同じ理由(ウェッジごとの簡約も頂点を末尾へ足す。§19)
		BuildMeshlets(mesh.base, skinned);
	}
}
