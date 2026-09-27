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
	class World;

	/**
	* World のスプリングアーム駆動(Docs/Design/SpringArm.md)。SpringArmComponent を持つ Entity を毎フレーム走査し、
	* 直接の子 Entity 群の local transform をアームの先端へ書く。
	*
	* 位相: Update 位相・priority 200 = ゲームロジック(0)と物理の書き戻し(100)の**後**、カメラ Director の Advance
	* (PreRender)の**前**。同フレームで「入力 → キャラクター移動 → 物理 → アーム → カメラ」が並ぶ。
	* 編集中の World でも動く(配置の確認のため)。ラグの時間はワールド時間(デバッグ Pause 中は 0 = 止まる)。
	* 衝突 probe は WorldPhysicsAttachment(同じ World)の PhysicsWorld::CastSphere。無ければ probe なしで置く。
	*
	* ラグ状態(遅らせた根元の位置/向き)はここが Entity ごとに持つ(コンポーネントは純データ)。コンポーネントが
	* 外れる/Entity が消えると捨てる(WorldObserver)。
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

		/** 評価済みのアーム数(統計/テスト用)。 */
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
			bool seen{ false };
		};

		void UpdateArm(Entity& entity, EntityHandle id, ArmState& state, float deltaSeconds);

		TickFunction _tick{};
		std::unordered_map<uint64_t, ArmState> _states{}; // EntityHandle raw → ラグ状態
	};
}
