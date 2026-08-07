#pragma once
#include <ZnAsset/AssetTypeIds.h> // kTypeId の単一真実
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/AssetId.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Containers/Span.h>
#include <memory>
#include <vector>

namespace zen
{
	struct LoadedSkinnedRenderMesh; // ZnMeshCook/SkinnedMesh.h(cooked バイト所有+view)
	struct LoadedSkinnedMeshLod;    // ZnMeshCook/SkinnedMesh.h(離散 LOD 1 段の view+しきい値)
	struct SkinnedRenderMeshView;   // ZnMeshCook/SkinnedMesh.h(cooked payload への非所有 view)

	/**
	* runtime のスキンメッシュ資産(Resource 層)。ResStaticMesh と同形で、cooked バイト列
	* (`LoadedSkinnedRenderMesh` = payload/bulk 所有+型付き view)のみを持つ。
	* GPU 実体(頂点/ウェイトバッファ・スキン済みキャッシュ)は renderer 側 RenderMeshSystem(全シーン共有)。
	*/
	class ResSkinnedMesh final : public Resource
	{
	public:
		/** wire 型 ID('MSKN')。C# `[AssetType(0x4E4B534Du)]` と一致。 */
		static constexpr uint32_t kTypeId{ kSkinnedMeshAssetTypeId };

		ZNENGINE_API ResSkinnedMesh();
		ZNENGINE_API ~ResSkinnedMesh() override;
		ZNENGINE_API ResSkinnedMesh(ResSkinnedMesh&&) noexcept;
		ZNENGINE_API ResSkinnedMesh& operator=(ResSkinnedMesh&&) noexcept;
		ResSkinnedMesh(const ResSkinnedMesh&) = delete;
		ResSkinnedMesh& operator=(const ResSkinnedMesh&) = delete;

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/**
		* 手続き生成: 骨格結合だけを持つ空メッシュ(MeshData()=null。描画には使えない)。
		* アニメ評価(WorldAnimationAttachment の skeleton 解決)だけを立てる dev/テスト用。
		*/
		ZNENGINE_API [[nodiscard]] static ResSkinnedMesh FromSkeletonBinding(const Guid& skeletonGuid);

		/** cooked データへの view(未ロード/失敗は null)。 */
		ZNENGINE_API [[nodiscard]] const SkinnedRenderMeshView* MeshData() const noexcept;

		/** 離散 LOD(LOD1..。空 = LOD なし。SkinnedMeshLod.md)。 */
		ZNENGINE_API [[nodiscard]] Span<const LoadedSkinnedMeshLod> Lods() const noexcept;

		/** 参照するアニメ骨格(SkinBinding の結合先)。 */
		[[nodiscard]] const Guid& SkeletonGuid() const noexcept { return _skeletonGuid; }

		[[nodiscard]] const Vector3f& BoundsMin() const { return _boundsMin; }
		[[nodiscard]] const Vector3f& BoundsMax() const { return _boundsMax; }

		/** slot 順の既定マテリアル(product 由来=永続 Materials 順。上書きが無い slot に使う)。 */
		[[nodiscard]] const std::vector<AssetId>& DefaultMaterials() const noexcept { return _defaultMaterials; }

	private:
		Guid _skeletonGuid{};
		std::vector<AssetId> _defaultMaterials{};
		Vector3f _boundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f _boundsMax{ 0.0f, 0.0f, 0.0f };
		std::unique_ptr<LoadedSkinnedRenderMesh> _mesh{};
	};
}
