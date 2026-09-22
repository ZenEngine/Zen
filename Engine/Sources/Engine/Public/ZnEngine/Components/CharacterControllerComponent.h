#pragma once
#include <ZnEngine/Entity/EntityComponent.h>

namespace zen
{
	/**
	* キャラクターコントローラ(純データ)。カプセルは Y 軸沿い・エンティティ原点 = カプセル中心。
	* 剛体系(RigidBody/Collider)とは排他: 本コンポーネントを持つエンティティは仮想キャラクター
	* (Jolt CharacterVirtual)として結線され、collider は無視される。
	*
	* **設計境界(UE CharacterMovementComponent の教訓)**: ここに置くのは「ソルバの寸法/制約
	* パラメータ」まで。移動モード(歩く/泳ぐ/壁走り)・入力解釈・ネットワーク予測・アニメ連携を
	* エンジン層(このコンポーネントや WorldPhysicsAttachment)へ足すと UE CMC の神クラス化を
	* 再演する — それらはゲームプレイ層(C#)の責務(詳細は ZnPhysics/PhysicsCharacter.h の設計境界)。
	*/
	ZNCLASS(RequireComponent = TransformComponent, DisallowMultiple, AddComponentMenu = "Physics/Character Controller") // 1 Entity = 1 キャラクター
	class ZNENGINE_API CharacterControllerComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] float GetRadius() const noexcept { return _radius; }
		[[nodiscard]] float GetHalfHeight() const noexcept { return _halfHeight; }
		[[nodiscard]] float GetMaxSlopeDegrees() const noexcept { return _maxSlopeDegrees; }
		[[nodiscard]] float GetMassKg() const noexcept { return _massKg; }

		void SetCapsule(float radius, float halfHeight) noexcept
		{
			_radius = radius;
			_halfHeight = halfHeight;
			MarkChanged();
		}

	private:
		ZNPROPERTY()
		float _radius{ 0.3f };

		// 円柱部の半分の高さ(全高 = 2 * (halfHeight + radius))。
		ZNPROPERTY()
		float _halfHeight{ 0.6f };

		// これ以下の斜面は「地面」(歩ける・ジャンプ可)。超えると滑る。
		ZNPROPERTY()
		float _maxSlopeDegrees{ 50.0f };

		// Dynamic 剛体を押すときの見かけ質量(kg)。
		ZNPROPERTY()
		float _massKg{ 70.0f };
	};
}
