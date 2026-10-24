#pragma once
#include <ZnCamera/CameraApi.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZEN_REFLECT_BODY(WorldSubsystem の型キー=TypeInfo)

#include <cstdint>
#include <unordered_map>

namespace zen
{
	class Entity;
	class SpringArmComponent;
	class World;

	/**
	* World のスプリングアーム駆動(Docs/Design/SpringArm.md)。World の型索引(`World::ComponentsOf<SpringArmComponent>()`。
	* Docs/Design/WorldTypeIndex.md)で全 SpringArmComponent を毎フレーム追加順に回し、直接の子 Entity 群の local transform を
	* アームの先端へ書く(Entity 数に依存しない)。
	*
	* 位相: Update 位相・priority 200 = ゲームロジック(0)と物理の書き戻し(100)の**後**、カメラ Director の Advance
	* (PreRender)の**前**。同フレームで「入力 → キャラクター移動 → 物理 → アーム → カメラ」が並ぶ。
	* 編集中の World でも動く(配置の確認のため)。ラグの時間はワールド時間(デバッグ Pause 中は 0 = 止まる)。
	* 衝突 probe は WorldPhysicsAttachment(同じ World)の PhysicsWorld::CastSphere。無ければ probe なしで置く。
	*
	* ラグ状態(遅らせた根元の位置/向き)はここが Entity ごとに持つ(コンポーネントは純データ)。同じ Entity に SpringArm が
	* 2 個あっても処理するのは最初の個体だけ(`FindComponentByType` と同じ個体)。コンポーネントが外れる/Entity が消えると
	* 捨てる(WorldObserver の OnComponentRemoving / OnEntityDestroyed。これが唯一の後始末で、Update 側のスイープは無い)。
	*/
	class ZNCAMERA_API WorldSpringArmAttachment final : public WorldSubsystem, public WorldObserver
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(フィールド登録なし=識別のみ)

	public:
		/** tickScheduler が null なら tick 登録しない(テストは Update() を直接呼ぶ)。 */
		WorldSpringArmAttachment(World& world, TickScheduler* tickScheduler);
		~WorldSpringArmAttachment() override;

		WorldSpringArmAttachment(const WorldSpringArmAttachment&) = delete;
		WorldSpringArmAttachment& operator=(const WorldSpringArmAttachment&) = delete;

		/**
		* 全 SpringArm を 1 回評価して子の transform を書く(tick 経由と等価。テスト/手動駆動用)。
		* deltaSeconds はラグの積分に使う(0 = 位置/向きのラグ状態は据え置き)。
		*/
		void Update(float deltaSeconds);

		/** ラグ状態を持つアーム Entity 数(統計/テスト用。Entity 単位 = 同一 Entity の同型 2 個目は数えない)。 */
		[[nodiscard]] size_t ArmCount() const noexcept { return _states.size(); }

		//--- WorldObserver(ラグ状態の後始末)---
		void OnEntityDestroyed(EntityHandle id, Entity& entity) override;
		void OnComponentRemoving(EntityHandle id, Entity& entity, EntityComponent& component) override;

	private:
		struct ArmState final
		{
			Vector3f laggedOrigin{ 0.0f, 0.0f, 0.0f };
			Quaternion laggedRotation{ Quaternion::Identity };
			bool initialized{ false };
		};

		/** 1 本のアームを評価する(arm は entity が持つ最初の SpringArmComponent。呼び手が索引から渡すので再検索しない)。 */
		void UpdateArm(Entity& entity, const SpringArmComponent& arm, EntityHandle id, ArmState& state, float deltaSeconds);

		TickFunction _tick{};
		std::unordered_map<uint64_t, ArmState> _states{}; // EntityHandle raw → ラグ状態
	};
}
