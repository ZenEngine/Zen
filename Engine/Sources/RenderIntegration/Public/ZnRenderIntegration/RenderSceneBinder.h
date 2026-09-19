#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnRenderIntegration/ComponentRenderBinder.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldObserver.h>     // World の直接操作(destroy/detach)でも binding をリークさせない
#include <ZnRenderer/EditorIconFeature.h>      // EditorIconHandle(kind 非依存の側面データ)
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class Entity;
	class EntityComponent;
	class ISkinnedPoseSource;
	class RenderResourceBridge;
	class RenderScene;
	class ResourceManager;
	class TypeInfo;
	class World;
	struct EditorIconRegistration;

	/**
	* World(シーンの真実)と RenderScene(render features・保持型)の**唯一の橋渡し**。
	*
	* 責務は「型に依らない部分」だけ:
	*  - entity 走査と変更駆動(mark → flush)、階層 transform の合成と子孫伝播
	*  - **可視性の漏斗**: 階層合成済みの可視性(Entity::IsVisibleInHierarchy)が偽の entity は
	*    「描画 component を 1 つも持たない entity」と同一に扱う(binding を解放し、binder には届かない)。
	*    型固有コードに可視性判定は存在しない = 後から増える feature も自動で従う。
	*  - component と binding の diff(消えた component の解放)、WorldObserver による自動後始末
	*  - エディタ開発アイコン(型 → グリフの宣言的登録)、GPU ピッキング ID の解決、選択セットの配布
	*  - アセット変化(Ready / reload / パス登録)の**影響 entity**の収集と再同期
	*
	* 型固有の acquire / update / release は <see cref="IComponentRenderBinder"/>(component 型ごと・
	* <see cref="ComponentRenderBinderRegistry"/> に登録)へ委ね、本クラスは binder の一覧を持つだけ。
	* 新しい描画 component 型は「binder クラス 1 つ+登録 1 行」で足せ、本クラス/RenderScene の編集は不要。
	*
	* handle は component に持たせず **side table**(runtime ComponentID → 追跡 binder)で持つ(component は
	* reflection 対象の純データのまま)。型固有の状態(feature handle 等)は各 binder が自分で所有する。
	*
	* 更新は **mark → flush(変更駆動)**: 変更した側はコンポーネントのセッター(内部で
	* EntityComponent::MarkChanged)か World::AddChangedEntity で「変更した」とマークするだけでよく、
	* <see cref="FlushChangedEntities"/>(毎フレーム PreRender・描画発行より前)が World の変更リストを
	* 引き取って <see cref="SyncEntity"/> する。粒度は per-entity(entity 全体を再導出)。
	*/
	class ZNRENDERINTEGRATION_API RenderSceneBinder final : public WorldObserver
	{
	public:
		RenderSceneBinder(World& world, RenderScene& scene, ResourceManager& resources,
			RenderResourceBridge& bridge);

		RenderSceneBinder(const RenderSceneBinder&) = delete;
		RenderSceneBinder& operator=(const RenderSceneBinder&) = delete;
		~RenderSceneBinder() override;

		/**
		* World の変更リスト(セッターの MarkChanged / 構造変更の AddChangedEntity が積む)を消費して
		* <see cref="SyncEntity"/> する(毎フレーム PreRender・描画発行より前に 1 回。所有側が呼ぶ)。
		* リストを引き取った**直後に** change tick を前進させるので、flush 中〜以降のマークは次フレームの
		* flush が拾う(取り零しなし)。重複 Entity はここで除く。
		*/
		void FlushChangedEntities();

		/** 結線先の RenderScene / GPU 実体ブリッジ(非所有)。地形ブラシ等、World と描画実体の両方を扱うブリッジ向けの口。 */
		[[nodiscard]] RenderScene& Scene() noexcept { return _scene; }
		[[nodiscard]] RenderResourceBridge& Bridge() noexcept { return _bridge; }

		/** entity 破棄: その全 binding を解放する。未登録 id は no-op(冪等)。 */
		void RemoveEntity(EntityHandle id);

		/** レベル全消し(BeginLoad): 全 binding を解放する。World 側の破棄より**先に**呼ぶこと。 */
		void Reset();

		/**
		* アセットパス登録(RegisterAssetPath)後の無効化・再解決の**単一入口**。applier は
		* `ResourceManager::RegisterGuidPath` とこれを呼ぶだけでよい:
		*  - 正本 Resource を detach(ホットリロード。旧世代は参照が生かし再バインドで自然死)
		*  - GPU 実体キャッシュ(bridge)の retire
		*  - 各 binder へ Reloaded / PathRegistered を通知し、影響 entity を再同期
		*/
		void OnAssetPathRegistered(const Guid& guid);

		/**
		* GPU ピッキング結果(PickingPass の pickingId)→ エンティティ(EntityHandle raw)の解決。
		* 0 / 未登録は 0 を返す(何もない)。採番はメッシュ/アイコン binding 生成時に行う。
		*/
		[[nodiscard]] uint64_t ResolvePickingId(uint32_t pickingId) const;

		/** 旧名互換(SkinnedLodView は ComponentRenderBinder.h へ移動)。 */
		using SkinnedLodView = zen::SkinnedLodView;

		/**
		* フレーム開始処理を全 binder へ配る(フレームに 1 回・描画より前・アニメ評価より後。EngineLoop が呼ぶ)。
		* スキンメッシュの palette / 境界 / 離散 LOD 確定はここで SkinnedMesh binder が行う。
		*/
		void BeginFrame(uint64_t frameIndex, const ISkinnedPoseSource* animation = nullptr,
			const SkinnedLodView& lodView = SkinnedLodView{});

		/** 旧名互換。<see cref="BeginFrame"/> と同じ。 */
		void UpdateSkinnedFrames(const uint64_t frameIndex, const ISkinnedPoseSource* animation = nullptr,
			const SkinnedLodView& lodView = SkinnedLodView{})
		{
			BeginFrame(frameIndex, animation, lodView);
		}

		/**
		* 選択セットを差し替える(複数選択)。全 binder の選択を解除してから、指定エンティティの
		* binding に選択フラグを立てる(選択アウトラインのマスク描画対象になる)。空 Span = 選択解除のみ。
		*/
		void SetSelectedEntities(Span<const uint64_t> entityRaws);

		/** 追跡中の binding 数(テスト/診断用。アイコンのみの component も 1 と数える)。 */
		[[nodiscard]] size_t TrackedComponentCount() const noexcept { return _components.size(); }

		/** entity が描画結線を 1 つでも持つか(テスト/診断用)。 */
		[[nodiscard]] bool IsEntityBound(EntityHandle id) const;

		//--- WorldObserver(World の直接操作でも binding をリークさせない自動後始末)---
		void OnEntityDestroyed(EntityHandle id, Entity& entity) override;
		void OnComponentRemoving(EntityHandle id, Entity& entity, EntityComponent& component) override;

		/**
		* entity の**完成**(component が全て付き、値も適用済み)。Engine 内で組み立てた entity
		* (Prefab の実体化など)を描画へ乗せる。OnComponentAdded ではフィールドがまだ初期値なので使えない。
		*/
		void OnEntityReady(EntityHandle id, Entity& entity) override;

	private:
		/** component 1 個の追跡記録(型固有の状態は binder が持つ。ここは「誰が追跡しているか」+側面データ)。 */
		struct ComponentRecord final
		{
			IComponentRenderBinder* binder{ nullptr }; // null = アイコンのみの component(カメラ等)
			uint64_t entityRaw{ 0 };
			// エディタ開発アイコン(kind 非依存の側面データ。EditorIconRegistry に登録のある component 型
			// だけ有効。iconPickingId はアイコン専用の採番 = メッシュの pickingId とは別)。
			EditorIconHandle icon{};
			uint32_t iconPickingId{ 0 };
		};

		/**
		* entity の現況(components)と手持ちの binding を突き合わせ、acquire/update/release する。
		* **entity 全体を再導出**するので、TransformComponent だけが変わった場合も mesh/light の transform が
		* 追随する。非表示 entity はここで binding を落とす。
		* propagateToDescendants = 子孫まで再導出するか。親 transform / 階層 / 可視性の変更(World が
		* Subtree としてマークしたもの)だけが true で、component に閉じた値の変更(ライトの強度など)は
		* false = この entity だけで止まる。子孫の world transform は親チェーンの TransformComponent だけで
		* 決まる(ComputeWorldTransform)ので、false で取り零しは出ない。
		*/
		void SyncEntity(Entity& entity, EntityHandle id, bool propagateToDescendants);

		/** 現況 component 1 個を upsert する。追跡対象なら true。 */
		bool SyncComponent(EntityComponent& component, const EntityRenderState& state);

		/** エディタ開発アイコンの upsert(側面データ)。 */
		void SyncEditorIcon(ComponentRecord& record, const EditorIconRegistration& registration, const EntityRenderState& state);

		/** binding を(あれば)解放して外す。未登録は no-op(冪等)。 */
		void ReleaseComponent(uint64_t componentId);

		/** component 型 → binder(完全一致優先 → 基底チェーン。結果は registry 世代でキャッシュ)。無ければ null。 */
		[[nodiscard]] IComponentRenderBinder* FindBinder(const TypeInfo& type);

		/** 全 binder へアセット変化を通知し、影響 entity(重複除去)を再同期する。 */
		void ResyncAffectedEntities(Span<const RenderAssetChange> changes);

		/** 非同期ロードの Ready(Hard 閉包込み)通知。fallback で描き始めた消費側をここで完成させる。 */
		void OnResourceReady(const Guid& id, AssetTypeId typeId);

		World& _world;                              // 非所有(EngineLoop が所有)
		RenderScene& _scene;
		ResourceManager& _resources;
		RenderResourceBridge& _bridge;              // Guid→GPU 実体(EngineLoop 所有・非所有参照)
		EditorIconFeature& _editorIcons;            // 実体は scene が所有
		PickingIdTable _picking{};                  // ピッキング ID の採番/解決(binder は context 経由で借りる)
		RenderBindContext _context;                 // binder へ渡す共有サービス(binder より先に構築・後に破棄)
		std::vector<std::unique_ptr<IComponentRenderBinder>> _binders{}; // 登録順(registry の index と一致)
		uint32_t _registryGeneration{ 0 };          // _binders を生成した registry 世代(後着登録の取り込み用)
		std::unordered_map<const TypeInfo*, IComponentRenderBinder*> _binderByType{}; // 型解決キャッシュ
		uint32_t _resourceReadyToken{ 0 };          // ResourceManager の Ready リスナー(ctor 登録・dtor 解除)

		/**
		* SyncEntity が「今この entity にある追跡中 ComponentID」を集める作業領域。再帰の深さ方向に積む
		* スタックとして使い(各呼び出しの区間 = [自分の base, size))、呼び出しごとの vector 確保を無くす。
		*/
		std::vector<uint64_t> _presentScratch{};
		std::vector<EntityHandle> _changedFlushScratch{}; // FlushChangedEntities の引き取り先(容量再利用)
		std::vector<EntityHandle> _subtreeFlushScratch{}; // うち子孫まで再導出が要るもの(ソート済みで二分探索)
		std::vector<uint64_t> _affectedScratch{};     // ResyncAffectedEntities の収集先(容量再利用)
		std::vector<Guid> _invalidatedMaterialsScratch{}; // BeginFrame のサンプラ設定変更で破棄された材質(容量再利用)
		std::unordered_map<uint64_t, ComponentRecord> _components{};    // runtime ComponentID → 追跡記録
		std::unordered_map<uint64_t, std::vector<uint64_t>> _entities{}; // EntityHandle raw → ComponentID 群(diff/解放用)
	};
}
