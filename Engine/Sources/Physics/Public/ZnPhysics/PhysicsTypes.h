#pragma once
#include <ZnPhysics/PhysicsApi.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <cstdint>

namespace zen
{
	/**
	* 剛体の安定ハンドル(Jolt BodyID の raw 値を不透明に運ぶ)。0 = 無効。
	* 生成した PhysicsWorld でのみ有効(ワールド間で持ち回らない)。
	*/
	struct PhysicsBodyId final
	{
		uint32_t value{ 0 };
		[[nodiscard]] bool IsValid() const noexcept { return value != 0; }
		[[nodiscard]] bool operator==(const PhysicsBodyId&) const noexcept = default;
	};

	/** 運動種別(Jolt EMotionType と1:1)。 */
	enum class PhysicsMotionType : uint8_t
	{
		Static = 0,   // 動かない(地形・建物)
		Kinematic,    // ゲーム側が transform を書く(プラットフォーム等。物理は押すだけ)
		Dynamic,      // シミュレーションが動かす
	};

	/** 衝突形状の種別。 */
	enum class PhysicsShapeType : uint8_t
	{
		Box = 0,
		Sphere,
		Capsule,
	};

	/**
	* 衝突形状の記述(MVP はプリミティブ3種。凸包/メッシュは cook 経路で後日)。
	* 寸法はワールドスケール適用済みの値を渡すこと(形状はスケールを持たない)。
	*/
	struct PhysicsShapeDesc final
	{
		PhysicsShapeType type{ PhysicsShapeType::Box };
		Vector3f halfExtents{ 0.5f, 0.5f, 0.5f }; // Box: 半辺長
		float radius{ 0.5f };                     // Sphere/Capsule
		float halfHeight{ 0.5f };                 // Capsule: 円柱部の半分の高さ(全高 = 2*(halfHeight+radius))
	};

	/** 剛体の生成記述。 */
	struct PhysicsBodyDesc final
	{
		PhysicsShapeDesc shape{};
		PhysicsMotionType motionType{ PhysicsMotionType::Static };
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
		float friction{ 0.5f };
		float restitution{ 0.0f };
		/** Dynamic のみ使用(kg)。0 以下 = 形状体積×既定密度(Jolt 既定=1000kg/m³)に任せる。 */
		float massKg{ 0.0f };
		/** 生成直後にスリープさせない(Dynamic 既定 true = 即シミュレーション対象)。 */
		bool activate{ true };
	};

	/** レイキャスト結果(closest hit)。 */
	struct PhysicsRayHit final
	{
		PhysicsBodyId body{};
		Vector3f position{ 0.0f, 0.0f, 0.0f }; // ワールド空間のヒット位置
		Vector3f normal{ 0.0f, 1.0f, 0.0f };   // ヒット面のワールド法線
		float fraction{ 1.0f };                // origin→end 上のヒット位置(0..1)
	};
}
