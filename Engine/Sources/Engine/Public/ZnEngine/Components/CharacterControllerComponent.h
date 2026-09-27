#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnCore/Strings/String.h>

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

		/** 衝突プリセット名(空 = カスタム。CollisionChannels.md)。既定 "Pawn"。 */
		[[nodiscard]] const String& CollisionPreset() const noexcept { return _collisionPreset; }
		void SetCollisionPreset(StringView preset) { _collisionPreset = String{ preset }; MarkChanged(); }
		[[nodiscard]] uint8_t ObjectChannel() const noexcept { return _objectChannel; }
		void SetObjectChannel(uint8_t channel) noexcept { _objectChannel = channel; MarkChanged(); }
		[[nodiscard]] uint64_t CollisionResponses() const noexcept { return _collisionResponses; }
		void SetCollisionResponses(uint64_t responses) noexcept { _collisionResponses = responses; MarkChanged(); }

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

		//--- 衝突チャネル(Docs/Design/CollisionChannels.md)。UE の Collision Presets / Object Type / Collision Responses と同形。
		//    preset が空でなければプロジェクト設定(WorldGameSettings::collisionPresets)のその名前を使い、下の 2 値は無視される
		//    (プリセットを直せば全配置に効く)。空 = カスタム(objectChannel + responses をそのまま使う)。
		//    responses = 32 チャネル × 2bit(0 Ignore / 1 Overlap / 2 Block)。既定 = プリセット Pawn(チャネル 2)。 ---
		ZNPROPERTY()
		String _collisionPreset{ u8"Pawn" };
		ZNPROPERTY()
		uint8_t _objectChannel{ 2 };
		ZNPROPERTY()
		uint64_t _collisionResponses{ 0xAAAAAAAAAAAAAAAAull };
	};
}
