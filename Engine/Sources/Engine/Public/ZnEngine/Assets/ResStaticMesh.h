#pragma once
#include <ZnAsset/AssetTypeNames.h> // 正典型名(cooker と共有)
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnMeshCook/CollisionPolicy.h> // CollisionDefaultPolicy / MeshCollisionRequest(Collision.md)
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Math/Vector3.h>
#include <atomic>
#include <memory>
#include <vector>

namespace zen
{
	class AssetChunkSource; // ZnAsset/AssetFile.h
	struct LoadedRenderMesh; // ZnMeshCook/RenderMesh.h(cooked バイト所有+view)
	struct RenderMeshView;   // ZnMeshCook/RenderMesh.h(cooked payload への非所有 view)
	struct MeshCollisionQuery; // ZnEngine/Assets/MeshCollisionView.h
	class ResStaticMesh;

	/**
	* 物理 bulk の常駐リース(Collision.md §3-3-b)。保持中は `ResStaticMesh::EvictPhysicsBulk` が延期される
	* (ワーカーが凸包点列を読んでいる間に解放されない)。RAII で必ず解放(キャンセル経路含む)。
	* **Res の寿命は別途 TResourcePtr でピンすること**(リースは evict だけを止め、Res 自体を延命しない)。
	*/
	class ZNENGINE_API PhysicsBulkLease final
	{
	public:
		PhysicsBulkLease() = default;
		~PhysicsBulkLease();
		PhysicsBulkLease(PhysicsBulkLease&& other) noexcept : _mesh{ other._mesh } { other._mesh = nullptr; }
		PhysicsBulkLease& operator=(PhysicsBulkLease&& other) noexcept;
		PhysicsBulkLease(const PhysicsBulkLease&) = delete;
		PhysicsBulkLease& operator=(const PhysicsBulkLease&) = delete;
		[[nodiscard]] bool IsValid() const noexcept { return _mesh != nullptr; }
		void Reset();

	private:
		friend class ResStaticMesh;
		explicit PhysicsBulkLease(const ResStaticMesh* mesh) noexcept : _mesh{ mesh } {}
		const ResStaticMesh* _mesh{ nullptr };
	};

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
		ZN_ASSET_TYPE(AssetTypeNames::kStaticMesh);

		ZNENGINE_API ResStaticMesh();
		ZNENGINE_API ~ResStaticMesh() override;
		ZNENGINE_API ResStaticMesh(ResStaticMesh&&) noexcept;
		ZNENGINE_API ResStaticMesh& operator=(ResStaticMesh&&) noexcept;
		ResStaticMesh(const ResStaticMesh&) = delete;
		ResStaticMesh& operator=(const ResStaticMesh&) = delete;


		/** cooked `.znasset` のバイト列を読み view を開く(device 非依存・要素コピー無し)。 */
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/** cooked データへの view(未ロード/復号失敗は null)。GPU 化は renderer 側 RenderMeshSystem(ブリッジ経由)が行う。 */
		[[nodiscard]] ZNENGINE_API const RenderMeshView* MeshData() const noexcept;

		/**
		* ページ化メッシュのページ本体(CAS blob。Docs/Design/MeshStreaming.md §4.7)。ロード時に開いてピンする(この世代の
		* ページだけを読む)。ページ化でないメッシュは null。
		*/
		[[nodiscard]] const std::shared_ptr<AssetChunkSource>& PageChunkSource() const noexcept { return _pageChunkSource; }

		//--- residency: **描画グループ**(頂点/index/meshlet/植生)と**物理グループ**(凸包点列/complex)を
		//    別々に常駐/解放する(Collision.md D2)。payload(subMeshes/ハル表/フラグ/既定方針)は常駐。
		//    Resource の EvictBulk/HasBulkResident は描画グループ(ブリッジが GPU upload 後に呼ぶ既存契約)。
		//    復元は EnsureCpuBulk(ChunkRef 再読)→ AdoptBulk が**欠けているグループだけ**引き取る。
		[[nodiscard]] bool SupportsBulkEviction() const override { return true; }
		ZNENGINE_API void EvictBulk() override;
		[[nodiscard]] bool HasBulkResident() const override { return !_bulkEvicted; }
		ZNENGINE_API void AdoptBulk(Resource& fresh) override;

		//--- 物理グループの residency(Collision.md §3-3)-------------------------------------
		/**
		* 物理 bulk を解放する。リース(PhysicsBulkLease)が生きている間は**延期**され false を返す
		* (リースが全て解放された後の次回呼び出し、または FlushDeferredPhysicsEvict で実行)。
		*/
		ZNENGINE_API bool EvictPhysicsBulk();
		[[nodiscard]] ZNENGINE_API bool HasPhysicsBulkResident() const noexcept;
		/** 延期された evict があり、リースが 0 なら実行する(ゲームスレッド)。実行したら true。 */
		ZNENGINE_API bool FlushDeferredPhysicsEvict();
		[[nodiscard]] bool HasPendingPhysicsEvict() const noexcept { return _physicsEvictPending; }
		/** 物理 bulk のリース(保持中は evict 延期。スレッド自由)。未ロードでも取れる(evict を止めるだけ)。 */
		[[nodiscard]] ZNENGINE_API PhysicsBulkLease AcquirePhysicsBulkLease() const noexcept;
		[[nodiscard]] uint32_t PhysicsBulkLeaseCount() const noexcept { return _physicsLeases.load(std::memory_order_acquire); }

		//--- コリジョン(Collision.md §3-1/§3-3)------------------------------------------------
		/** 既定コリジョン方針(cook が焼いた C# CollisionDefault)。 */
		[[nodiscard]] ZNENGINE_API CollisionDefaultPolicy CollisionDefault() const noexcept;
		/** 物理 bulk+フラグ+既定方針の内容ハッシュ(形状キャッシュの世代キー)。未ロード = 0。 */
		[[nodiscard]] uint64_t CollisionHash() const noexcept { return _collisionHash; }
		/**
		* 要求(配置側の mode)を既定方針で解決し、状態付きで形状データを返す(4 状態。MeshCollisionView.h)。
		* Ready の span は物理 bulk を指す = 保持中は AcquirePhysicsBulkLease で evict を止めること。
		*/
		[[nodiscard]] ZNENGINE_API MeshCollisionQuery CollisionData(MeshCollisionRequest request) const noexcept;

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
		[[nodiscard]] const std::vector<ResourceId>& DefaultMaterials() const noexcept { return _defaultMaterials; }

	private:
		Vector3f _boundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f _boundsMax{ 0.0f, 0.0f, 0.0f };
		uint32_t _vertexCount{ 0 }; // 統計キャッシュ(bulk evict 後も残る。LoadProduct が設定)
		uint32_t _indexCount{ 0 };
		bool _bulkEvicted{ false }; // 描画グループを EvictBulk 済み(payload/物理グループは独立)
		bool _physicsEvictPending{ false }; // リース中に EvictPhysicsBulk が要求された(リース 0 で実行)
		uint64_t _collisionHash{ 0 };
		mutable std::atomic<uint32_t> _physicsLeases{ 0 }; // 物理 bulk のリース数(ワーカーからも増減)
		std::vector<ResourceId> _defaultMaterials{};
		std::unique_ptr<LoadedRenderMesh> _mesh{}; // cooked バイト所有+view(GPU 化はブリッジ層)
		std::shared_ptr<AssetChunkSource> _pageChunkSource{}; // ページ化メッシュのページ本体(null = ページ化でない)

		friend class PhysicsBulkLease;
		void ReleasePhysicsBulkLease() const noexcept;
	};
}
