#pragma once
#include <ZnAsset/AssetTypeIds.h> // kTypeId の単一真実
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/AssetId.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Math/Vector3.h>
#include <memory>
#include <vector>

namespace zen
{
	struct LoadedRenderMesh; // ZnMeshCook/RenderMesh.h(cooked バイト所有+view)
	struct RenderMeshView;   // ZnMeshCook/RenderMesh.h(cooked payload への非所有 view)

	/**
	* runtime のメッシュ資産(Resource 層)。identity(基底 Guid)+ ローカル bounds + **cooked バイト列
	* (`LoadedRenderMesh` = payload/bulk 所有+型付き view)のみ**を持つ。GPU 実体(頂点/インデックス
	* バッファ)はここでは作らない — Guid→GPU 実体の対応はブリッジ層(RenderIntegration の
	* RenderMeshSystem=全シーン共有)が持つ(Engine は Renderer を知らない。O3DE の ModelAsset/Model 分離と同形)。
	*
	* `Serialize` は `.znasset` のバイト列を読み込んで view を開くだけ(要素コピー無し)。
	* `LoadedRenderMesh` は前方宣言のまま公開ヘッダに実体を出さない(private 境界維持)ため
	* `unique_ptr<LoadedRenderMesh>`(特殊メンバは .cpp で out-of-line)。
	*/
	class ResStaticMesh final : public Resource
	{
	public:
		/** wire 型 ID(.znasset ヘッダ assetTypeId)。C# `[AssetType(0x4853544Du)]` と一致。 */
		static constexpr uint32_t kTypeId{ kStaticMeshAssetTypeId };

		ZNENGINE_API ResStaticMesh();
		ZNENGINE_API ~ResStaticMesh() override;
		ZNENGINE_API ResStaticMesh(ResStaticMesh&&) noexcept;
		ZNENGINE_API ResStaticMesh& operator=(ResStaticMesh&&) noexcept;
		ResStaticMesh(const ResStaticMesh&) = delete;
		ResStaticMesh& operator=(const ResStaticMesh&) = delete;

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		/** cooked `.znasset` のバイト列を読み view を開く(device 非依存・要素コピー無し)。 */
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/** cooked データへの view(未ロード/復号失敗は null)。GPU 化は renderer 側 RenderMeshSystem(ブリッジ経由)が行う。 */
		ZNENGINE_API [[nodiscard]] const RenderMeshView* MeshData() const noexcept;

		//--- residency: レンダー CPU(頂点/index/meshlet)が bulk。GPU upload 後は Evict でき、
		//    payload(subMeshes/凸包/フラグ)と complex コリジョンチャンクは常駐のまま
		//    (物理・可視化・bounds は evict 後も動く)。復元は EnsureCpuBulk(ChunkRef 再読)。
		[[nodiscard]] bool SupportsBulkEviction() const override { return true; }
		ZNENGINE_API void EvictBulk() override;
		[[nodiscard]] bool HasBulkResident() const override { return !_bulkEvicted; }
		ZNENGINE_API void AdoptBulk(Resource& fresh) override;

		[[nodiscard]] const Vector3f& BoundsMin() const { return _boundsMin; }
		[[nodiscard]] const Vector3f& BoundsMax() const { return _boundsMax; }

		//--- 統計(LoadProduct でキャッシュ。EvictBulk 後=view の span が空でも読める)。
		[[nodiscard]] uint32_t VertexCount() const noexcept { return _vertexCount; }
		[[nodiscard]] uint32_t IndexCount() const noexcept { return _indexCount; }
		/** UV チャネル数。cooked レンダー頂点(StaticMeshVertex)は単一 UV 固定なので現状常に 1。 */
		[[nodiscard]] uint32_t UvChannelCount() const noexcept { return _mesh != nullptr ? 1u : 0u; }

		/**
		* slot 順の既定マテリアル(ヘッダ RegistryMeta.MaterialSlots 由来。未指定 slot は無効 id)。
		* コンポーネント側の上書き(OverrideMaterials)が無い slot に使う。参照先のロード自体は
		* ヘッダ ImportMap(Hard)の fan-out が担うため、ここは対応表だけ持つ。
		*/
		[[nodiscard]] const std::vector<AssetId>& DefaultMaterials() const noexcept { return _defaultMaterials; }

	private:
		Vector3f _boundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f _boundsMax{ 0.0f, 0.0f, 0.0f };
		uint32_t _vertexCount{ 0 }; // 統計キャッシュ(bulk evict 後も残る。LoadProduct が設定)
		uint32_t _indexCount{ 0 };
		bool _bulkEvicted{ false }; // レンダー CPU bulk を EvictBulk 済み(payload/complex は常駐のまま)
		std::vector<AssetId> _defaultMaterials{};
		std::unique_ptr<LoadedRenderMesh> _mesh{}; // cooked バイト所有+view(GPU 化はブリッジ層)
	};
}
