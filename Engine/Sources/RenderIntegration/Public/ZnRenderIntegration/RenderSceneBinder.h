#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnRenderer/SkinFrameUpdate.h>
#include <ZnRenderIntegration/ComponentRenderBinder.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldObserver.h>     // World の直接操作(destroy/detach)でも binding をリークさせない
#include <ZnRenderer/EditorIconFeature.h>      // EditorIconHandle(kind 非依存の側面データ)
#include <ZnRenderer/RenderMeshSystem.h>       // PrepareResult(メッシュの GPU への準備の結果)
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
	* handle は component に持たせず **side table**(runtime ComponentHandle → 追跡 binder)で持つ(component は
	* reflection 対象の純データのまま)。型固有の状態(feature handle 等)は各 binder が自分で所有する。
	*
	* 更新は **mark → flush(変更駆動)**: 変更した側はコンポーネントのセッター(内部で
	* EntityComponent::MarkChanged)か World::AddChangedEntity で「変更した」とマークするだけでよく、
	* <see cref="FlushChangedEntities"/>(毎フレーム Extract・描画発行より前)が World の自分宛ての未消費表
	* (本クラスは <see cref="ChangeSink"/> として購読する。Docs/Design/ComponentBinding.md R3)を引き取って
	* <see cref="SyncEntity"/> する。粒度は per-entity(entity 全体を再導出)。entity ごとの変更の種類
	* (<see cref="ChangeKind"/> の OR)を binder へ渡し、姿勢だけの変更は binder が upsert を省ける(R2)。
	*
	* **単一 writer 契約**(RenderSceneWriteGate): 描画シーンへの書き込みは同期点(FlushChangedEntities /
	* BeginFrame と、その直前の遅延破棄 flush)へ集める。Ready / 資産イベント / 選択はここへ繰り延べ、
	* 描画がシーンを読んでいる間(freeze)の書き込みは assert。entity の寿命に縛られる解放
	* (*Immediate 破棄・Reset)だけは即時のまま = 窓外書き込みとしてゲートが数える。
	*/
	class ZNRENDERINTEGRATION_API RenderSceneBinder final : public WorldObserver, public ChangeSink
	{
	public:
		RenderSceneBinder(World& world, RenderScene& scene, ResourceManager& resources,
			RenderResourceBridge& bridge);

		RenderSceneBinder(const RenderSceneBinder&) = delete;
		RenderSceneBinder& operator=(const RenderSceneBinder&) = delete;
		~RenderSceneBinder() override;

		/** binder へ渡している共有サービス(Entity を介さない producer = World Partition の静的ジオメトリも同じものを使う)。 */
		[[nodiscard]] const RenderBindContext& BindContext() const noexcept { return _context; }

		/**
		* World の自分宛ての未消費表(セッターの MarkChanged / 構造変更の AddChangedEntity が積む)を引き取って
		* <see cref="SyncEntity"/> する(毎フレーム Extract・描画発行より前に 1 回。所有側が呼ぶ)。
		* 表は entity ごとに 1 件(World が併合済み)。引き取った**直後に** change tick を前進させる(フレームの区切り)。
		* flush 中〜以降のマークは表へ再び入り、次フレームの flush が拾う(取り零しなし)。
		*
		* apply = 同期点の末尾で、binder が積んだ所有 packet(RenderSceneUpdate)をどうするか。
		*  - Immediate(既定): その場で RenderScene::ApplyUpdate へ渡す(プレビュー・テスト・ツール)。
		*  - Deferred: 適用せずに残す。呼び手が TakePendingUpdate で取り出してフレームパケットへ載せ、適用した後に
		*    CompleteUpdate を呼ぶ(フレーム駆動側 = EngineLoop)。
		*/
		enum class SyncPointApply : uint8_t
		{
			Immediate,
			Deferred,
		};
		void FlushChangedEntities(SyncPointApply apply = SyncPointApply::Immediate);

		/**
		* 積んである所有 packet を取り出す(連番を採番する)。true = out 有効。false = 積んだ物が無い(ID 台帳の同期点はここで締める)。
		* 取り出した packet は呼び手が適用し、結果を CompleteUpdate へ渡すこと。
		*/
		[[nodiscard]] bool TakePendingUpdate(RenderSceneUpdate& out);
		/** TakePendingUpdate で取り出した packet の適用結果を受け取り、ID 台帳の同期点を締める。 */
		void CompleteUpdate(const RenderSceneUpdateResult& result);

		/** 結線先の RenderScene / GPU 実体ブリッジ(非所有)。地形ブラシ等、World と描画実体の両方を扱うブリッジ向けの口。 */
		[[nodiscard]] RenderScene& Scene() noexcept { return _scene; }
		[[nodiscard]] RenderResourceBridge& Bridge() noexcept { return _bridge; }

		/**
		* メッシュの GPU への準備の結果を受け取る(フレーム駆動側が、描画の走っていない時に配る。§7-6)。
		* 自分の bridge が頼んだ物について後始末をし、準備ができた資産は「描画の準備ができた」として積む
		* (次の FlushChangedEntities が、その資産を参照する entity を結び直す = 資産の Ready と同じ経路)。
		*/
		void OnMeshPreparationResults(Span<const RenderMeshSystem::PrepareResult> results);

		/**
		* entity 破棄: その全 binding を解放する。未登録 id は no-op(冪等)。
		* 同期点の窓(かバリア)の中ならその場で解放する。**窓の外なら描画シーンへ書かず、次の FlushChangedEntities の先頭へ
		* 繰り延べる**(呼んだ直後から IsEntityBound は false)。所有 packet 経路(ライト)の「外す」はどちらでも積むだけで、
		* 次の同期点の packet に載る。
		*/
		void RemoveEntity(EntityHandle id);

		/**
		* レベル全消し(BeginLoad): 全 binding を解放する。World 側の破棄より**先に**呼ぶこと。
		* 即時に行う。描画側の所有物の寿命操作なので中でバリア(RenderSceneBarrierScope)を開く。
		*/
		void Reset();

		/**
		* アセットパス登録(RegisterAssetPath)後の無効化・再解決の**単一入口**。applier は
		* `ResourceManager::RegisterGuidPath` とこれを呼ぶだけでよい:
		*  - 正本 Resource を detach(ホットリロード。旧世代は参照が生かし再バインドで自然死)
		*  - GPU 実体キャッシュ(bridge)の retire
		*  - 各 binder へ Reloaded / PathRegistered を通知し、影響 entity を再同期
		* detach だけ即時。描画シーン側(retire と再同期)は次の <see cref="FlushChangedEntities"/> で適用する。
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
			const SkinnedLodView& lodView = SkinnedLodView{}, SyncPointApply apply = SyncPointApply::Immediate);

		/**
		* BeginFrame(Deferred) が求めたスキニングの入力を取り出す(フレーム駆動側がフレームパケットへ載せ、ApplySkinFrame で適用する)。
		* true = out 有効。false = このフレームの入力が無い(BeginFrame を Deferred で呼んでいない / スキンメッシュの binder が無い)。
		*/
		[[nodiscard]] bool TakePendingSkinFrame(SkinFrameUpdate& out);

		/** 旧名互換。<see cref="BeginFrame"/> と同じ。 */
		void UpdateSkinnedFrames(const uint64_t frameIndex, const ISkinnedPoseSource* animation = nullptr,
			const SkinnedLodView& lodView = SkinnedLodView{}, const SyncPointApply apply = SyncPointApply::Immediate)
		{
			BeginFrame(frameIndex, animation, lodView, apply);
		}

		/**
		* 選択セットを差し替える(複数選択)。全 binder の選択を解除してから、指定エンティティの
		* binding に選択フラグを立てる(選択アウトラインのマスク描画対象になる)。空 Span = 選択解除のみ。
		* 反映は次の <see cref="FlushChangedEntities"/>(同期点)。要求は後勝ち。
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
		* ここでは変更マークを積むだけで、結線は次の <see cref="FlushChangedEntities"/> が行う。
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
		* change = この entity に積まれた変更(部品ごとの種類。`KindFor(serial)` が None の部品は触らない = 追跡だけ保つ。
		* entityWide なら全部品に `kind`。Transform だけなら binder は upsert を省ける)。
		* propagateToDescendants = 子孫まで再導出するか。親 transform / 階層 / 可視性の変更(World が
		* Subtree としてマークしたもの)だけが true で、component に閉じた値の変更(ライトの強度など)は
		* false = この entity だけで止まる。子孫の world transform は親チェーンの TransformComponent だけで
		* 決まる(ComputeWorldTransform)ので、false で取り零しは出ない。子孫へは **Transform** として渡す
		* (子孫自身の Fields / Structure は子孫自身の記録が運ぶ。伝播範囲は Kind と独立の軸 = R2)。
		*/
		void SyncEntity(Entity& entity, EntityHandle id, const EntityChangeRecord& change, bool propagateToDescendants);

		/** 現況 component 1 個を upsert する。追跡対象なら true。 */
		bool SyncComponent(EntityComponent& component, const EntityRenderState& state, ChangeKind kind);

		/** エディタ開発アイコンの upsert(側面データ)。 */
		void SyncEditorIcon(ComponentRecord& record, const EditorIconRegistration& registration, const EntityRenderState& state);

		/** binding を(あれば)解放して外す。未登録は no-op(冪等)。 */
		void ReleaseComponent(uint64_t componentHandle);
		/** いま描画シーンへ書いてよいか(同期点の窓かバリアの中)。 */
		[[nodiscard]] static bool CanWriteSceneNow() noexcept;
		/** 窓の外で起きた破棄 / 取り外しの解放を行う(flush の先頭)。 */
		void FlushPendingReleases();

		/** component 型 → binder(完全一致優先 → 基底チェーン。結果は registry 世代でキャッシュ)。無ければ null。 */
		[[nodiscard]] IComponentRenderBinder* FindBinder(const TypeInfo& type);

		/** 全 binder へアセット変化を通知し、影響 entity(重複除去)を再同期する。 */
		void ResyncAffectedEntities(Span<const RenderAssetChange> changes);

		/** 非同期ロードの Ready(Hard 閉包込み)通知。繰り延べキューへ積むだけ(適用は同期点)。 */
		void OnResourceReady(const Guid& id, AssetTypeId typeId);
		/** ロード失敗の確定通知。繰り延べキューへ積むだけ(適用は同期点)。 */
		void OnResourceFailed(const Guid& id, AssetTypeId typeId);
		/**
		* テクスチャ(資源または GPU 実体)の状態が変わった: 待っていた通常の材質は結線を捨てて引き直す(Reloaded を outChanges へ)、
		* それを使う動的インスタンスには焼き直しの印を立てる(DynamicMaterialInstance.md §5)。
		*/
		void OnTextureStateChanged(const Guid& textureId, std::vector<RenderAssetChange>& outChanges);
		/** 使われ方が宣言された資産がロード済みのテクスチャなら、バインドを待たずに GPU 実体と常駐要求を用意する。 */
		void PrepareDeclaredTexture(const Guid& id);

		/**
		* 同期点まで繰り延べた資産イベント。通知(PumpLoads / エディタメッセージ)は描画シーンを触らず、
		* FlushChangedEntities の先頭が到着順に適用する(RenderSceneWriteGate の単一 writer 契約)。
		*/
		struct PendingAssetEvent final
		{
			enum class Kind : uint8_t { Ready, Failed, PathRegistered, Unloaded, RenderReady, Destroyed };
			Kind kind{ Kind::Ready };
			Guid guid{};
			AssetTypeId typeId{};                     // PathRegistered 以外
			uint32_t generation{ 0 };                 // Destroyed のみ: 消えたインスタンスの世代
			std::vector<RenderAssetChange> reloaded{}; // PathRegistered のみ: Reload が detach した Resource(Kind::Reloaded)
		};

		/** 繰り延べた資産イベントを到着順に適用する(flush の先頭)。 */
		void ApplyPendingAssetEvents();
		/** fallback で描き始めた消費側を完成させる(Ready の適用本体)。 */
		void ApplyResourceReady(const Guid& id, AssetTypeId typeId);
		/** GPU 実体キャッシュの retire と影響 entity の再同期(パス登録の適用本体)。 */
		void ApplyAssetPathRegistered(const Guid& guid, const std::vector<RenderAssetChange>& reloaded);
		/** World の自分宛ての未消費表を引き取って SyncEntity する(flush の本体)。 */
		void FlushChangedEntityList();
		/** 繰り延べた選択セットを binding へ反映する(flush の末尾 = 同フレームに生成された entity にも効く)。 */
		void ApplyPendingSelection();

		/**
		* binder が積んだ所有 packet(_pendingUpdate)を RenderScene::ApplyUpdate へ渡し、ID 台帳の同期点を締める。
		* 同スレッドの今は即適用。sim と描画を重ねる段ではここがキューへの push になる(binder は無変更)。
		*/
		void ApplyPendingUpdate();

		World& _world;                              // 非所有(EngineLoop が所有)
		RenderScene& _scene;
		ResourceManager& _resources;
		RenderResourceBridge& _bridge;              // Guid→GPU 実体(EngineLoop 所有・非所有参照)
		EditorIconFeature& _editorIcons;            // 実体は scene が所有
		PickingIdTable _picking{};                  // ピッキング ID の採番/解決(binder は context 経由で借りる)
		// 所有 packet 経路(§7-4)。binder が積み、core が同期点の末尾(と即時解放の直後)に RenderScene::ApplyUpdate へ渡す。
		RenderSceneUpdate _pendingUpdate{};
		SkinFrameUpdate _pendingSkinFrame{};        // BeginFrame が求めたスキニングの入力(Immediate はその場で適用して空にする)
		RenderObjectIds _objectIds{};
		uint64_t _updateSequence{ 0 };
		// 常駐要求の状態が変わったテクスチャの通し番号(RenderResourceBridge::CollectTextureResidencyChangesSince の読み位置)。
		uint64_t _fullResidencySequence{ 0 };
		std::vector<Guid> _fullResidencyScratch{};
		std::vector<Guid> _waitingMaterialsScratch{};
		// 参照の使われ方の宣言(ResourceManager::CollectUsageDeclarationsSince の読み位置)。
		uint64_t _usageDeclarationSequence{ 0 };
		std::vector<Guid> _usageDeclarationScratch{};
		std::vector<RenderAssetChange> _textureChangeScratch{};
		RenderBindContext _context;                 // binder へ渡す共有サービス(binder より先に構築・後に破棄)
		std::vector<std::unique_ptr<IComponentRenderBinder>> _binders{}; // 登録順(registry の index と一致)
		uint32_t _registryGeneration{ 0 };          // _binders を生成した registry 世代(後着登録の取り込み用)
		std::unordered_map<const TypeInfo*, IComponentRenderBinder*> _binderByType{}; // 型解決キャッシュ
		uint32_t _resourceFailedToken{ 0 };         // ResourceManager の失敗リスナー(ctor 登録・dtor 解除)
		uint32_t _resourceUnloadToken{ 0 };         // ResourceManager の解放リスナー(World Partition のセル単位の解放)
		uint32_t _resourceDestroyedToken{ 0 }; // 資産の 1 世代が消えた通知(静的メッシュの GPU 実体の退役)
		uint32_t _resourceReadyToken{ 0 };          // ResourceManager の Ready リスナー(ctor 登録・dtor 解除)

		/**
		* SyncEntity が「今この entity にある追跡中 ComponentHandle」を集める作業領域。再帰の深さ方向に積む
		* スタックとして使い(各呼び出しの区間 = [自分の base, size))、呼び出しごとの vector 確保を無くす。
		*/
		std::vector<uint64_t> _presentScratch{};
		std::vector<EntityChangeRecord> _changeRecordsScratch{}; // FlushChangedEntities の引き取り先(World::TakeChanges の swap 先。容量再利用)
		std::vector<uint64_t> _affectedScratch{};     // ResyncAffectedEntities の収集先(容量再利用)
		std::vector<Guid> _invalidatedMaterialsScratch{}; // BeginFrame のサンプラ設定変更で破棄された材質(容量再利用)
		std::vector<PendingAssetEvent> _pendingAssetEvents{}; // 同期点待ちの資産イベント(到着順)
		std::vector<Guid> _preparedMeshScratch{};             // OnMeshPreparationResults の作業用
		std::vector<uint64_t> _pendingReleases{};     // 同期点待ちの解放(窓の外で破棄 / 取り外された component の ComponentHandle)
		std::vector<uint64_t> _pendingSelection{};    // 同期点待ちの選択セット(後勝ち)
		bool _hasPendingSelection{ false };           // 空セット(選択解除)と「要求なし」を区別する
		std::unordered_map<uint64_t, ComponentRecord> _components{};    // runtime ComponentHandle → 追跡記録
		std::unordered_map<uint64_t, std::vector<uint64_t>> _entities{}; // EntityHandle raw → ComponentHandle 群(diff/解放用)
	};
}
