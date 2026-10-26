#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/ChangeSink.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace zen
{
	class Entity;
	class EntityComponent;

	/**
	* 結線層(World のコンポーネント → 層の実体。物理の剛体・アニメの評価器など)の共通契約(Docs/Design/ComponentBinding.md §4)。
	*
	* 層ごとに違う場所へ穴が開く(Ready 後の Added を見ない・プロパティ変更が効かない・資産待ちの再試行が別経路で二度結線する)
	* のを構造で防ぐため、「いつ結線し、いつ外し、変更をどう反映するか」をここに寄せる。層は型固有の 5 つだけを書く:
	*  - <see cref="IsRelevant"/>        : 自分が見るコンポーネントか
	*  - <see cref="Bind"/>              : Entity 1 つを結線する(冪等。既にあれば作り直し)
	*  - <see cref="Unbind"/>            : 結線を外す(冪等)
	*  - <see cref="OnBoundEntityChanged"/>: 結線済み Entity の変更を Live(その場更新)/ Rebind(作り直し)/ None に分類する。既定 = Rebind
	*  - <see cref="CollectReadyPending"/>: 資産待ちが解けた Entity を答える(結線はしない)
	*
	* 契約(D4 / D5):
	*  - Ready(完成)/ 結線済み Entity への Added / 変更(ChangeSink)/ 資産待ちの解除は**即処理せず**「結線要求」として Entity 単位に
	*    併合し、層の同期点 <see cref="ProcessBindRequests"/>(層の tick の先頭)で処理する。OnComponentAdded の時点ではフィールドが
	*    初期値なので、即結線すると初期値で結線する。同期点なら適用済み。
	*  - 即時なのは Removing / Destroyed の解除だけ(寿命に縛られる)。Removing の後は同期点で現況から結線し直す(残った部品で結線、
	*    何も無ければ NotNeeded)。
	*  - Bind 要求は Changed を吸収する(Bind の後に残った Changed で再 Rebind しない)。Ready でない Entity の Added / Changed は捨てる
	*    (Ready で丸ごと結線)。処理時に Entity が死んでいる要求は失効。
	*  - 結線の有無(<see cref="IsBound"/>)は基底が持つ。層の固有状態(ハンドル・ボディ)は層の側表。
	*  - 要求の処理順 = 積まれた順(同じ入力から同じ結果)。
	*  - 子孫への波及: 変更の記録に subtree が立っていれば(Transform の変更・親替え)、その Entity の結線済みの子孫へ
	*    `Transform` の変更(entityWide)として届ける(親が動けば子のワールド姿勢も変わる。ナビの障害物・静的な当たりなど)。
	*
	* World への購読(観測者・変更)は ctor / dtor の RAII。World より先に破棄する(WorldSubsystemCollection の Deinitialize)。
	* Ready → Attach(EntityLifecycle.md)へ進んでも、入口が OnEntityReady から Attach に替わるだけで層は書き直さない(D8)。
	*/
	class ZNENGINE_API WorldBindingSubsystem : public WorldSubsystem, protected WorldObserver, protected ChangeSink
	{
	public:
		/** Bind の結果。Pending = 資産待ち(層が自分の pending 表に積み、解けたら CollectReadyPending で答える)。 */
		enum class BindResult : uint8_t
		{
			Bound,     // 結線した(IsBound = true)
			Pending,   // 資産待ち。結線は無い。後で CollectReadyPending → Bind 要求に戻る
			NotNeeded, // 結線する部品が無い(結線は無い)
			Failed,    // 構築に失敗(結線は無い。後日の修復は初回扱い)
		};

		/** 結線済み Entity の変更の反映方法。 */
		enum class ChangeAction : uint8_t
		{
			None,   // 何もしない(自分の書き戻しなど)
			Live,   // 層がその場で更新済み
			Rebind, // 作り直す(基底が Bind を呼ぶ)
		};

		explicit WorldBindingSubsystem(World& world);
		~WorldBindingSubsystem() override;

		/**
		* 同期点: 変更の表を引き取り、資産待ちの解除を集め、積まれた結線要求を処理する。層の tick の先頭で呼ぶ
		* (物理 = Step の前、アニメ = 評価の前)。Ready 直後に結線を期待するテスト・ツールもこれを呼ぶ。
		*/
		void ProcessBindRequests();

		/** 結線要求を積む(次の同期点で Bind。既にあれば併合)。層の外から明示的に作り直させる口。 */
		void RequestBind(EntityHandle id);

		[[nodiscard]] bool IsBound(EntityHandle id) const noexcept;
		[[nodiscard]] size_t BoundEntityCount() const noexcept { return _bound.size(); }
		/** 未処理の結線要求の数(テスト / 診断用)。 */
		[[nodiscard]] size_t PendingBindRequestCount() const noexcept { return _requestOrder.size(); }
		/** Bind を呼んだ累計回数(テスト用: 併合と失効の検証 = 同じ同期点で二度作り直していない)。 */
		[[nodiscard]] uint64_t BindCallCount() const noexcept { return _bindCalls; }

	protected:
		//--- 層が実装する(型固有)---
		/** この層が見るコンポーネントか(Transform は含めない: 全 Entity が持つので、結線済み Entity の変更としてだけ届く)。 */
		[[nodiscard]] virtual bool IsRelevant(const EntityComponent& component) const = 0;
		/**
		* Entity 1 つを結線する(冪等。既に結線があれば作り直す。作り直しで持ち越す状態 = 速度・履歴は層の責務)。
		* Entity は生きていて Ready。関係するコンポーネントが無ければ NotNeeded(基底が結線無しとして記録する)。
		*/
		[[nodiscard]] virtual BindResult Bind(EntityHandle id, Entity& entity) = 0;
		/** 結線を外す(冪等。pending の表からも外す)。Destroyed では結線の有無に関わらず呼ばれる。 */
		virtual void Unbind(EntityHandle id) = 0;
		/**
		* 関係するコンポーネント 1 つが外れる(直前。まだ読める)。既定 = Entity の結線を全部外す。
		* 戻り値 = Entity の結線が無くなったか(部分的に外して結線が残るなら false)。
		*/
		virtual bool UnbindComponent(EntityHandle id, Entity& entity, EntityComponent& component);
		/**
		* 結線済み Entity に変更が届いた(change = その同期点までに積まれた変更の併合。`change.kind` は種類の OR、
		* `change.ComponentChanged(serial)` でどの部品が変わったかを引ける。部品の列挙は「変わった」までで、どの値かは言わない =
		* 層が今の値と結線時の値(署名)を比べて決める。<see cref="AnyRelevantChanged"/> が偽なら自分の部品は触られていない)。
		* 既定 = Rebind(「反映されない」より「作り直す」が常に正しい)。Live を返すときは層がその場で更新済みであること。
		*/
		[[nodiscard]] virtual ChangeAction OnBoundEntityChanged(EntityHandle id, Entity& entity, const EntityChangeRecord& change);
		/** 資産待ち(Bind が Pending を返した Entity)のうち、待ちが解けたものを out へ足す(結線はしない。基底が Bind 要求に併合する)。 */
		virtual void CollectReadyPending(std::vector<EntityHandle>& out);
		/** 同期点の末尾(要求を処理し終えた後)。層の後始末(持ち越した参照の解放など)。既定 = 何もしない。 */
		virtual void OnBindRequestsProcessed();

		/** Entity が関係するコンポーネントを 1 つでも持つか(IsRelevant の走査)。 */
		[[nodiscard]] bool HasRelevantComponent(const Entity& entity) const;
		/**
		* 変更の中に関係するコンポーネントが入っているか(entityWide = 部品を特定できない変更なら、関係する部品を持つ限り真)。
		* 偽なら自分の部品は触られていない(Entity の Transform ビットだけ、または他の層の部品の変更)= 署名の計算を省ける。
		*/
		[[nodiscard]] bool AnyRelevantChanged(const Entity& entity, const EntityChangeRecord& change) const;

		//--- WorldObserver(基底が実装する契約。層は override しない)---
		void OnEntityReady(EntityHandle id, Entity& entity) override;
		void OnComponentAdded(EntityHandle id, Entity& entity, EntityComponent& component) override;
		void OnComponentRemoving(EntityHandle id, Entity& entity, EntityComponent& component) override;
		void OnEntityDestroyed(EntityHandle id, Entity& entity) override;

	private:
		struct BindRequest final
		{
			bool bind{ false };              // Ready / Added / 資産待ち解除 / 明示(Changed を吸収する)
			EntityChangeRecord changed{};    // 結線済み Entity の変更の併合(bind が無いときだけ意味を持つ)
		};

		void MergeRequest(EntityHandle id, bool bind, const EntityChangeRecord* changed);
		/** subtree の変更: 結線済みの子孫へ Transform の変更(entityWide)を併合する(再帰)。 */
		void PropagateSubtreeChange(World& world, const Entity& entity);
		void EraseRequest(EntityHandle id);
		void ApplyBind(EntityHandle id, Entity& entity);

		std::vector<EntityHandle> _requestOrder{};               // 積まれた順(処理順 = 決定的)
		std::unordered_map<uint64_t, BindRequest> _requests{};   // EntityHandle raw → 併合済みの要求
		std::unordered_set<uint64_t> _bound{};                   // 結線済み Entity
		std::vector<EntityChangeRecord> _changeScratch{};        // TakeChanges の swap 先(容量再利用)
		std::vector<EntityHandle> _pendingScratch{};             // CollectReadyPending の出力先(容量再利用)
		std::vector<EntityHandle> _processingOrder{};            // 処理中の要求(処理中に積まれた要求は次回へ)
		uint64_t _bindCalls{ 0 };
	};
}
