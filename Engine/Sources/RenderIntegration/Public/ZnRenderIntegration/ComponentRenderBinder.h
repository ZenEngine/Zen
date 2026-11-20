#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnRenderer/RenderCommandList.h> // RenderSceneCommands(描画側へのコマンドを積む口)
#include <ZnRenderer/RenderObjectId.h>    // 種類ごとの RenderObjectId
#include <ZnEngine/Entity/EntityComponent.h> // ComponentHandle
#include <ZnEngine/Entity/ChangeSink.h>      // ChangeKind(Sync に渡す変更の種類)
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	struct SkinFrameUpdate;
	class EntityComponent;
	class ISkinnedPoseSource;
	class RenderResourceBridge;
	class RenderScene;
	class ResourceManager;
	class TypeInfo;
	class World;

	/**
	* entity 側の導出済み状態。SyncEntity が entity ごとに 1 回計算し、その entity の全 component の
	* binder へ同じ値を渡す(component 側で親チェーンを辿らない)。
	*/
	struct EntityRenderState final
	{
		uint64_t entityRaw{ 0 };            // 所属 entity(EntityHandle raw)
		Matrix44f transform{};              // world 行列(階層合成済み)
		Vector3f translation{};             // world 位置
		Quaternion rotation{ Quaternion::Identity }; // world 回転
	};

	/**
	* GPU ピッキング ID の採番台帳(結線層の core が所有し、binder は <see cref="RenderBindContext"/> 経由で借りる)。
	* ID → entity の解決は core の ResolvePickingId が担うので、binder は「採番して feature に渡す/解放する」だけ。
	* 0 は「何もない」(ID ターゲットのクリア値)なので採番しない。解放後の番号は再利用しない(誤ピック回避)。
	*/
	class ZNRENDERINTEGRATION_API PickingIdTable final
	{
	public:
		/** entity へ紐づく新しい ID を採番する(1 始まり・単調増加)。 */
		[[nodiscard]] uint32_t Allocate(uint64_t entityRaw);
		/** 採番を解放する(0 / 未登録は no-op)。 */
		void Free(uint32_t pickingId);
		/** ID → entity raw(0 / 未登録は 0)。 */
		[[nodiscard]] uint64_t Resolve(uint32_t pickingId) const;
		/** 全解放(採番カウンタは進めたまま)。 */
		void Clear();

	private:
		std::unordered_map<uint32_t, uint64_t> _entities{};
		uint32_t _next{ 1 };
	};

	/**
	* RenderObjectId の採番台帳(producer 側 = 結線層の core が所有し、binder は context 経由で借りる)。
	* 解放した index は、すぐ再利用してよい: コマンドは積んだ順に適用されるので、「外す(古い世代)→ 作る(同じ index の
	* 新しい世代)」は必ずその順で届く。generation は index ごとに単調増加(再利用時に +1)= 適用側が遅着を弾ける。
	*/
	class ZNRENDERINTEGRATION_API RenderObjectIdAllocator final
	{
	public:
		/** 型の無い番号(台帳の中だけで使う。外へは TRenderObjectIdAllocator が種類の型を付けて渡す)。 */
		struct Slot final
		{
			uint32_t index{ 0 };
			uint32_t generation{ 0 };
		};
		[[nodiscard]] Slot Allocate();
		/** 解放(無効 / 未割当は no-op)。index は次の Allocate から再利用される。 */
		void Release(Slot id);
		/** 全解放(Reset)。generation は進めたまま(古いコマンドが新しい個体に当たらない)。 */
		void Clear();

		[[nodiscard]] size_t LiveCount() const noexcept { return _live; }

	private:
		std::vector<uint32_t> _generations{}; // index → 現在の世代(0 = 未使用)
		std::vector<uint32_t> _free{};        // 再利用可能な index
		size_t _live{ 0 };
	};

	/** 1 種類ぶんの採番台帳(その種類の ID 型だけを出し入れする = 別の種類の ID を返すとコンパイルエラー)。 */
	template<class IdT>
	class TRenderObjectIdAllocator final
	{
	public:
		[[nodiscard]] IdT Allocate()
		{
			const RenderObjectIdAllocator::Slot slot{ _slots.Allocate() };
			return IdT{ slot.index, slot.generation };
		}
		void Release(const IdT id) { _slots.Release(RenderObjectIdAllocator::Slot{ id.index, id.generation }); }
		[[nodiscard]] size_t LiveCount() const noexcept { return _slots.LiveCount(); }

	private:
		RenderObjectIdAllocator _slots{};
	};

	/** 種類ごとの採番台帳(ID の空間は種類ごと = 描画側の Feature ごとの表と同じ index 空間)。 */
	struct RenderObjectIds final
	{
		TRenderObjectIdAllocator<PointLightObjectId> pointLights{};
		TRenderObjectIdAllocator<SpotLightObjectId> spotLights{};
		TRenderObjectIdAllocator<DirectionalLightObjectId> directionalLights{};
		TRenderObjectIdAllocator<StaticMeshObjectId> staticMeshes{};   // StaticMeshComponent の結線と、World Partition の静的ジオメトリの受け手が共有する
		TRenderObjectIdAllocator<SkinnedMeshObjectId> skinnedMeshes{};
		TRenderObjectIdAllocator<FogVolumeObjectId> fogVolumes{};
		TRenderObjectIdAllocator<ReflectionProbeObjectId> reflectionProbes{};
		TRenderObjectIdAllocator<DecalObjectId> decals{};
		TRenderObjectIdAllocator<OceanObjectId> oceans{};
		TRenderObjectIdAllocator<TerrainObjectId> terrains{};
		TRenderObjectIdAllocator<RiverObjectId> rivers{};
		TRenderObjectIdAllocator<SplineMeshObjectId> splineMeshes{};
		TRenderObjectIdAllocator<HairGroomObjectId> hairGrooms{};
		TRenderObjectIdAllocator<HairInstanceObjectId> hairInstances{};
		TRenderObjectIdAllocator<EffectObjectId> effects{};
		TRenderObjectIdAllocator<FoliageScatterObjectId> foliageScatters{}; // 散布 / ペイント / 焼き込み配置 / 実行時生成の結線が共有する
	};

	/**
	* binder が結線に使う共有サービス群(core が所有し、binder の生成時に渡す。binder の寿命中は有効)。
	* binder は World / RenderScene / ResourceManager / bridge を**ここからだけ**引く。
	*
	* **commands / objectIds**(§7-7 の最終形。全種類): binder は feature を呼ばず、
	* `commands.Push<u8"名前">(&Feature::Method, 値...)` で、Feature のメソッド 1 つと値の引数を積む。描画物は、`objectIds` の
	* 自分の種類の台帳で採番した RenderObjectId で指す。積んだ順に、描画側で、ちょうど 1 回適用される(順序は積む順で決める:
	* 作る → 選択、状態 → 外す、のように、後から効かせたい物を後に積む)。
	*/
	struct RenderBindContext final
	{
		World& world;
		RenderScene& scene;
		ResourceManager& resources;
		RenderResourceBridge& bridge;
		PickingIdTable& picking;
		RenderObjectIds& objectIds;
		RenderSceneCommands commands; // この scene 宛てのコマンドを積む口
	};

	/**
	* アセット側の変化(非同期ロード完了 / ホットリロード / パス登録)。core が通知し、binder は
	* 「自分の binding のうち影響を受ける entity」を答える(<see cref="IComponentRenderBinder::CollectAffectedEntities"/>)。
	* core が重複を除いて SyncEntity し直す=binder は再同期の手続きを自分で持たない。
	*/
	struct RenderAssetChange final
	{
		enum class Kind : uint8_t
		{
			/** 非同期ロードの Ready(Hard 閉包込み)。id/typeId = 完了した Resource。初回解決待ちの完成に使う。 */
			Ready,
			/** ホットリロードで detach された(新世代のロードが積まれた)。id/typeId = detach された Resource。 */
			Reloaded,
			/** アセットパスが登録された(後着依存の再試行契機)。id = 登録 Guid、typeId = 0(型不明)。 */
			PathRegistered,
		};

		Kind kind{ Kind::Ready };
		Guid id{};
		AssetTypeId typeId{};
	};

	/**
	* スキンメッシュ離散 LOD 選択の視点(invalid = LOD0 固定)。
	* 優先順: r.SkinnedMesh.ForceLod(グローバルデバッグ)> forceLod(視点別=プレビュー窓の
	* preview.lod 等)> 画面被覆率の自動選択。
	*/
	struct SkinnedLodView final
	{
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		float tanHalfFovY{ 0.5773503f }; // 60deg 相当
		bool valid{ false };
		int32_t forceLod{ -1 };          // -1 = 自動
	};

	/** フレーム開始(描画より前・アニメ評価より後)に全 binder へ渡す文脈。 */
	struct RenderFrameContext final
	{
		uint64_t frameIndex{ 0 };
		const ISkinnedPoseSource* animation{ nullptr }; // null 可(ポーズ供給なし=bind pose)
		SkinnedLodView lodView{};
		/**
		* スキニングの毎フレームの入力の書き先(必ず有効)。SkinnedMesh の binder は描画シーンへ直接書かず、求めた値を
		* ここへ積む(適用は RenderSceneBinder::BeginFrame の末尾か、フレームパケット経由)。
		*/
		SkinFrameUpdate* skinFrame{ nullptr };
	};

	enum class ComponentSyncResult : uint8_t
	{
		/** この component は描画結線を持たない(参照なし等)。core は追跡から外す。 */
		NotTracked,
		/** 結線あり(binder が状態を保持している)。 */
		Tracked,
	};

	/**
	* **コンポーネント型 1 系統ぶんの描画結線**(World の component → render feature の handle)。
	* 結線層の core(RenderSceneBinder)が「型に依らない部分」——entity 走査・変更駆動・階層 transform・
	* 可視性・diff による解放・エディタアイコン・ピッキング ID の解決・選択セットの配布——を担い、
	* 型固有の acquire / update / release だけをここに委ねる。
	*
	* 契約:
	*  - 1 RenderSceneBinder(= 1 World)につき binder インスタンスは 1 つ。状態(ComponentHandle → handle 群)は
	*    binder 自身が所有する(core は「どの binder が追跡しているか」しか持たない)。
	*  - <see cref="Sync"/> は冪等(同じ入力で何度呼んでも同じ結果)。core は entity 全体を再導出するので、
	*    transform だけの変更でも呼ばれる。そのとき kind は Transform だけ = binder は資産の解決や upsert を省いて
	*    姿勢の更新だけで済ませてよい(省くかどうかは binder の判断。Kind を見ない binder は従来どおり全部 upsert)。
	*  - <see cref="Release"/> は冪等(未追跡の ComponentHandle は no-op)。core は NotTracked を返された component
	*    にも念のため Release を呼ぶ。
	*  - **可視性・選択の判定ロジックは書かない**。core が「隠れた entity の component は Sync されず Release される」
	*    を保証するので、binder は常に「見えている前提」で結線してよい。
	*  - 参照アセットの未解決/差し替えは <see cref="CollectAffectedEntities"/> で「影響 entity」を返すだけ。
	*    再同期は core が SyncEntity で行う(自分で SyncEntity を呼ばない)。
	*/
	class ZNRENDERINTEGRATION_API IComponentRenderBinder
	{
	public:
		virtual ~IComponentRenderBinder();

		/** 担当する component 型(派生型も含めてマッチ。core は完全一致優先→基底チェーンで解決する)。 */
		[[nodiscard]] virtual const TypeInfo& ComponentType() const noexcept = 0;

		/**
		* component の現況を feature へ upsert する(結線なし=NotTracked)。
		* kind = この同期点でその entity に積まれた変更の種類の OR(Docs/Design/ComponentBinding.md R2 / §2.2):
		*  - Transform だけ: 姿勢の更新だけで足りる(binding があれば SetTransform 相当。無ければ通常の upsert)
		*  - Fields を含む: 値の差し替え(今までの upsert)
		*  - Structure を含む: 作り直してよい(今は upsert で吸収。Release + 再 Sync に切り替えるのは binder の判断)
		* 子孫への伝播(親の姿勢の変更)で呼ばれるときは Transform。資産イベントの再同期は Structure。
		*/
		[[nodiscard]] virtual ComponentSyncResult Sync(EntityComponent& component, const EntityRenderState& state, ChangeKind kind) = 0;

		/** binding を解放する(未追跡は no-op)。 */
		virtual void Release(ComponentHandle componentHandle) = 0;

		/** 全 binding を解放する(レベル全消し・破棄)。 */
		virtual void ReleaseAll() = 0;

		/**
		* アセット変化の影響を受ける entity(raw)を out へ追加する(重複可。core が除く)。
		* 既定 = 影響なし(アセット参照を持たない型)。
		*/
		virtual void CollectAffectedEntities(const RenderAssetChange& change, std::vector<uint64_t>& out);

		/**
		* 他の entity の変更 / 破棄の影響を受ける entity(raw)を out へ追加する(重複可)。自分の component を持たない entity が
		* 結果に効く型向け(例: 川の流れの焼きは近くの岩のコライダーを障害物に読む)。changed = この同期点で変わった entity
		* (まだ生きている)、destroyed = 破棄される entity(raw だけ。GetEntity は引かない)。core は changed なら同じ同期点で、
		* destroyed なら次の同期点で out を再同期する。既定 = 影響なし。頻繁に呼ばれる(毎同期点)ので binding が無ければ即 return。
		*/
		virtual void CollectAffectedByEntityChanges(Span<const uint64_t> changed, Span<const uint64_t> destroyed, std::vector<uint64_t>& out);

		/** フレーム開始処理(per-frame の状態確定。既定 = 何もしない)。 */
		virtual void BeginFrame(const RenderFrameContext& frame);

		/** 選択フラグを全解除する(既定 = 何もしない)。 */
		virtual void ClearSelection();

		/** 選択フラグを設定する(未追跡は no-op。既定 = 何もしない)。 */
		virtual void SetSelected(ComponentHandle componentHandle, bool selected);
	};

	/** binder の生成関数(1 RenderSceneBinder につき 1 回呼ばれる。context は binder より長生き)。 */
	using ComponentRenderBinderFactory = std::unique_ptr<IComponentRenderBinder> (*)(const RenderBindContext& context);
}
