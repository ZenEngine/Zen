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
	* **設計境界(Docs/Design/CharacterPhysics.md)**: ここに置くのは「ソルバの寸法/制約パラメータ」まで。
	* 移動モード(歩く/泳ぐ/壁走り)・重力の積分・入力解釈・ネットワーク予測・アニメ連携はゲームプレイ層(C#)の責務
	* (エンジン層 = このコンポーネントや WorldPhysicsAttachment は、ゲームが決めた速度で衝突を解くだけ)。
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

		/** 表示補間(Docs/Design/PhysicsDisplayInterpolation.md §3.5)。false = Transform に最新の固定ステップの位置をそのまま書く。 */
		[[nodiscard]] bool Interpolate() const noexcept { return _interpolate; }
		void SetInterpolate(bool interpolate) noexcept { _interpolate = interpolate; MarkChanged(); }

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

		// 表示補間: Transform に、直前 2 つの固定ステップを描画フレームの時刻で補間した位置を書く(最大 1 歩遅れ)。
		// false = 最新の歩をそのまま(遅れ無し・描画が物理より速いと階段状)。全体の既定は CVar physics.DisplayInterpolation。
		ZNPROPERTY()
		bool _interpolate{ true };
	};
}
