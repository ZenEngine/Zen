#pragma once
#include <ZnEngine/Entity/EntityComponent.h>

namespace zen
{
	/**
	* 剛体の運動種別(Engine 純データ。Physics 層の型は Engine に出さない=結線層がマップする)。
	*/
	ZNENUM()
	enum class PhysicsBodyMotion : uint8_t
	{
		Static = 0, // 動かない(コライダーのみのエンティティも Static 扱い)
		Kinematic,  // ゲーム側が transform を書く(物理は押すだけ)
		Dynamic,    // シミュレーションが動かす(transform は物理が書き戻す)
	};

	/**
	* 剛体コンポーネント(純データ)。同一エンティティの ColliderComponent 派生と組で使う
	* (コライダーのみ = Static、本コンポーネント併設で運動種別/質量/摩擦を指定)。
	* 物理への結線は WorldPhysicsAttachment(PhysicsIntegration)が行う。
	*/
	ZNCLASS(RequireComponent = TransformComponent, DisallowMultiple, AddComponentMenu = "Physics/Rigid Body") // 1 Entity = 1 剛体
	class ZNENGINE_API RigidBodyComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] PhysicsBodyMotion GetMotionType() const noexcept { return _motionType; }
		void SetMotionType(PhysicsBodyMotion motion) noexcept { _motionType = motion; MarkChanged(); }

		[[nodiscard]] float GetMassKg() const noexcept { return _massKg; }
		[[nodiscard]] float GetFriction() const noexcept { return _friction; }
		[[nodiscard]] float GetRestitution() const noexcept { return _restitution; }

	private:
		ZNPROPERTY()
		PhysicsBodyMotion _motionType{ PhysicsBodyMotion::Dynamic };

		// 質量(kg)。0 以下 = 形状体積×既定密度に任せる(Jolt 既定 1000kg/m³)。Dynamic のみ有効。
		ZNPROPERTY()
		float _massKg{ 0.0f };

		ZNPROPERTY()
		float _friction{ 0.5f };

		// 反発係数(0=完全非弾性)。
		ZNPROPERTY()
		float _restitution{ 0.0f };
	};
}
