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
		// 質量・摩擦・反発は結線済みの剛体へその場で反映される(作り直さない = 速度・表示履歴が連続。ComponentBinding.md §4.4)。
		void SetMassKg(float massKg) noexcept { _massKg = massKg; MarkChanged(); }
		void SetFriction(float friction) noexcept { _friction = friction; MarkChanged(); }
		void SetRestitution(float restitution) noexcept { _restitution = restitution; MarkChanged(); }

		/** 表示補間(Docs/Design/PhysicsDisplayInterpolation.md §3.5)。false = Transform に最新の固定ステップの姿勢をそのまま書く。 */
		[[nodiscard]] bool Interpolate() const noexcept { return _interpolate; }
		void SetInterpolate(bool interpolate) noexcept { _interpolate = interpolate; MarkChanged(); }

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

		// 表示補間: Dynamic の Transform に、直前 2 つの固定ステップを描画フレームの時刻で補間した姿勢を書く(最大 1 歩遅れ)。
		// false = 最新の歩をそのまま(遅れ無し・描画が物理より速いと階段状)。全体の既定は CVar physics.DisplayInterpolation。
		ZNPROPERTY()
		bool _interpolate{ true };
	};
}
