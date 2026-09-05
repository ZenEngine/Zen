#pragma once
#include <ZnPhysicsIntegration/PhysicsIntegrationApi.h>
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnPhysics/PhysicsCharacter.h>
#include <ZnEngine/Entity/EntityId.h>
#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnEngine/Entity/WorldSubsystem.h> // 基底(per-world サブシステム)
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZEN_REFLECT_BODY(WorldSubsystem の型キー=TypeInfo)

#include <ZnCore/Functional/InplaceFunction.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace zen
{
	class Entity;
	class World;

	/**
	* World に添付する**物理アスペクト一式**(WorldRenderAttachment と同形。合成ルートが添付する)。
	* World は Engine 層の文脈のまま(Physics を知らない)、剛体表現はこの添付物が後付けする。
	*
	* 役割:
	*  - component(Collider/RigidBody)⇄ Jolt 剛体の結線(WorldObserver の RAII 購読 =
	*    DestroyEntity 直呼びでも剛体がリークしない)
	*  - 固定タイムステップ(accumulator。Update 位相の tick でゲームロジックの後に実行)
	*  - Dynamic 剛体の transform 書き戻し + 移動通知(描画反映はセッターの MarkChanged → binder flush が自動)
	*
	* 結線条件(優先順):
	*  1. CharacterControllerComponent(剛体系と排他)
	*  2. ColliderComponent 派生(明示プリミティブ)
	*  3. StaticMeshComponent(collisionEnabled)= **メッシュ内包コリジョン**。cooked 凸包があれば
	*     凸包、無ければトライメッシュ(Static 限定)。リソース未ロード時は pending に積み
	*     Step() 冒頭で再試行する。
	* RigidBodyComponent が無ければ Static。結線タイミングは OnEntityReady(Prefab 等の完成通知)。
	* エディタ SceneSync 経路は NotifyEntityReady を発火しないため、必要なら BindEntity を直接呼ぶ
	* (将来 SceneSync 側で統合)。
	* MVP 制約: 形状はワールドスケール焼き込み(メッシュ系は ScaledShape)で生成し、以後のスケール
	* 変更・collider 値の live 変更には追従しない(re-bind で反映)。メッシュ形状の共有キャッシュは
	* 未実装(エンティティごとに構築。インスタンス数が増えたら Guid キー共有を導入)。
	*/
	class ZNPHYSICSINTEGRATION_API WorldPhysicsAttachment final : public WorldSubsystem, public WorldObserver
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(フィールド登録なし=識別のみ)

	public:
		/** 固定タイムステップ設定。 */
		struct Settings final
		{
			float fixedDeltaSeconds{ 1.0f / 60.0f };
			uint32_t maxStepsPerFrame{ 4 }; // ヒッチ時の spiral-of-death 防止(超過分は捨てる)
		};

		/**
		* World を購読し、Update 位相(priority 100 = 既定 0 のゲーム更新の後)へ固定 tick を登録する。
		* tickScheduler が null なら tick 登録しない(テストは Step() を直接呼ぶ)。
		*/
		WorldPhysicsAttachment(World& world, TickScheduler* tickScheduler, const Settings& settings = {});
		~WorldPhysicsAttachment(); // observer/tick の RAII 解除 + 全剛体破棄

		WorldPhysicsAttachment(const WorldPhysicsAttachment&) = delete;
		WorldPhysicsAttachment& operator=(const WorldPhysicsAttachment&) = delete;

		[[nodiscard]] PhysicsWorld& Physics() noexcept { return _physics; }
		[[nodiscard]] const PhysicsWorld& Physics() const noexcept { return _physics; }

		/**
		* エンティティを物理へ結線する(ColliderComponent 派生が無ければ no-op)。結線済みなら
		* 一度外して作り直す(collider 値変更の反映もこれで行う)。
		*/
		void BindEntity(Entity& entity, EntityId id);

		/** 結線を外して剛体を破棄する(未結線は no-op)。 */
		void UnbindEntity(EntityId id);

		/**
		* 可変フレーム dt を accumulator へ積み、固定ステップを 0 回以上実行して Dynamic の
		* transform を書き戻す(tick 経由と等価。テスト/手動駆動用)。
		*/
		void Step(float deltaSeconds);

		/**
		* 物理が transform を書いたエンティティの通知(汎用フック。描画反映は SetLocalTransform の
		* MarkChanged → binder flush が自動で行うため、描画用途の結線は不要になった)。
		*/
		void SetEntityMovedCallback(InplaceFunction<void(EntityId)> callback) { _onEntityMoved = std::move(callback); }

		/**
		* 各固定ステップの**直前**に呼ばれるフック(引数 = その固定ステップの dt)。
		*
		* この添付が持つアキュムレータを、シミュレーション位相の唯一の刻みにするための継ぎ目。
		* ゲームプレイ(スクリプトの FixedStep)をここへ結線すると、「スクリプト 1 回 → 物理 1 ステップ」
		* が必ず 1:1 で交互になる。それぞれが独立にアキュムレータを持つと、ヒッチのたびに回数と順序が
		* ズレて、再現の難しい挙動差になる。結線するのは合成ルート(この層は呼び先を知らない)。
		*/
		void SetPreStepCallback(InplaceFunction<void(float)> callback) { _onPreStep = std::move(callback); }

		//--- キャラクター(CharacterControllerComponent で結線されたエンティティ)の操作。
		//    **意図して最小**: 水平の希望速度 + ジャンプ + 接地状態の読み出しだけ。移動モードの
		//    ステートマシン・入力解釈をここへ足すと UE CMC の神クラス化を再演する(境界の詳細は
		//    ZnPhysics/PhysicsCharacter.h)。それらはゲームプレイ層(C#)の責務。 ---

		/** 水平の希望速度(ワールド m/s。Y 成分は無視)。次の固定ステップから効く。未結線 = false。 */
		bool SetCharacterMoveVelocity(EntityId id, const Vector3f& horizontalVelocity);

		/** 接地していれば次の固定ステップで上向き初速 jumpSpeed を与える。未結線 = false。 */
		bool RequestCharacterJump(EntityId id, float jumpSpeed);

		/** キャラクターの接地状態(未結線 = false)。 */
		bool TryGetCharacterGroundState(EntityId id, PhysicsGroundState& outState) const;

		/** 結線済み剛体数(テスト/統計用。キャラクターは含まない)。 */
		[[nodiscard]] size_t BindingCount() const noexcept { return _bindings.size(); }

		/** 結線済みキャラクター数(テスト/統計用)。 */
		[[nodiscard]] size_t CharacterCount() const noexcept { return _characters.size(); }

		//--- WorldObserver(World の直接操作でも剛体をリークさせない自動後始末)---
		void OnEntityReady(EntityId id, Entity& entity) override;
		void OnEntityDestroyed(EntityId id, Entity& entity) override;
		void OnComponentRemoving(EntityId id, Entity& entity, EntityComponent& component) override;

	private:
		struct BodyBinding final
		{
			PhysicsBodyId body{};
			bool dynamic{ false }; // 書き戻し対象(Dynamic のみ)
		};

		/** キャラクター結線(仮想キャラクター + 次ステップへの入力)。 */
		struct CharacterBinding final
		{
			std::unique_ptr<PhysicsCharacter> character{};
			Vector3f moveVelocity{ 0.0f, 0.0f, 0.0f }; // 水平の希望速度(毎ステップ適用・保持)
			float pendingJumpSpeed{ 0.0f };            // 次ステップで消費(接地時のみ)
		};

		/**
		* キャラクターの 1 固定ステップ: 速度合成(水平=希望速度・垂直=重力積分/接地で 0/ジャンプ)
		* → collide & slide。**この速度合成が本添付の「移動ロジック」の上限**(CMC 化防止の境界)。
		*/
		void UpdateCharacters(float fixedDeltaSeconds);

		/** 固定ステップ後の書き戻し(アクティブな Dynamic + キャラクター。スリープ中はスキップ)。 */
		void WriteBackTransforms();

		/** 物理のワールド position/rotation を TransformComponent へ書き戻して移動通知する。 */
		void WriteBackEntityTransform(EntityId id, const Vector3f& position, const Quaternion* rotation);

		/** StaticMesh 内包コリジョンの結線を試みる(リソース未ロードなら pending 登録して false)。 */
		bool TryBindStaticMesh(Entity& entity, EntityId id);

		/** Terrain(HeightField。セクタ = 1 Static Body)の結線を試みる(未ロードなら pending)。 */
		bool TryBindTerrain(Entity& entity, EntityId id);

		/** pending(メッシュ未ロードで結線できなかったエンティティ)の再試行。Step() 冒頭で呼ぶ。 */
		void RetryPendingMeshBindings();

		World& _world;
		TickScheduler* _tickScheduler{ nullptr };
		Settings _settings{};
		PhysicsWorld _physics;
		std::unordered_map<uint64_t, BodyBinding> _bindings{};        // EntityId raw → 剛体
		std::unordered_map<uint64_t, std::vector<PhysicsBodyId>> _terrainBodies{}; // EntityId raw → 地形セクタ Body 群
		std::unordered_map<uint64_t, CharacterBinding> _characters{}; // EntityId raw → 仮想キャラクター
		std::unordered_set<uint64_t> _pendingMeshBindings{};          // メッシュロード待ちの結線

		TickFunction _fixedTick{};
		float _accumulator{ 0.0f };
		InplaceFunction<void(EntityId)> _onEntityMoved{};
		InplaceFunction<void(float)> _onPreStep{}; // 各固定ステップ直前(合成ルートがスクリプトへ結線)
	};

	/** World の物理添付を引く(**添付済みが前提**の文脈用。未添付は check 失敗)。 */
	[[nodiscard]] ZNPHYSICSINTEGRATION_API WorldPhysicsAttachment& GetWorldPhysicsAttachment(World& world);
}
