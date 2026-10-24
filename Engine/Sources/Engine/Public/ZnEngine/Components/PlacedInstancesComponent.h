#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResPlacedInstances.h> // TResourcePtr<ResPlacedInstances> は kTypeId/基底に完全型が要る
#include <cstdint>

namespace zen
{
	/**
	* 焼き込み配置(Docs/Design/ProceduralLandscape.md §6)の個体列をレベルへ載せる。参照する product('PLCD')は
	* `zen bake-placement` が地形の WorldData とバイオーム定義から焼いたもの。位置は地形原点基準 = この entity の
	* 平行移動を地形 entity と同じにする(地形と同じ entity に付けるのが既定)。
	* 描画は結線層(PlacedInstancesRenderBinder)が型(メッシュ)ごとに FoliageFeature の焼き込みモードへ流す
	* (GPU 直書き。CPU に行列は作らない)。品質 tier(0=Low/1=Med/2=High)は essential でない個体だけを間引く。
	* 衝突体(collision=Static の型)は WorldPhysicsAttachment が Jolt へ静的ボディとして登録する(L4)。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Landscape/Placed Instances")
	class ZNENGINE_API PlacedInstancesComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const TResourcePtr<ResPlacedInstances>& Placed() const noexcept { return _placed; }
		void SetPlaced(TResourcePtr<ResPlacedInstances> placed) noexcept { _placed = placed; MarkChanged(); }

		[[nodiscard]] int32_t QualityTier() const noexcept { return _qualityTier; }
		void SetQualityTier(int32_t tier) noexcept { _qualityTier = tier; MarkChanged(); }
		[[nodiscard]] float CullDistance() const noexcept { return _cullDistance; }
		void SetCullDistance(float value) noexcept { _cullDistance = value; MarkChanged(); }
		[[nodiscard]] float FadeWidth() const noexcept { return _fadeWidth; }
		void SetFadeWidth(float value) noexcept { _fadeWidth = value; MarkChanged(); }
		[[nodiscard]] float ImpostorDistance() const noexcept { return _impostorDistance; }
		void SetImpostorDistance(float value) noexcept { _impostorDistance = value; MarkChanged(); }
		[[nodiscard]] float ImpostorFadeWidth() const noexcept { return _impostorFadeWidth; }
		void SetImpostorFadeWidth(float value) noexcept { _impostorFadeWidth = value; MarkChanged(); }
		[[nodiscard]] bool CollisionEnabled() const noexcept { return _collisionEnabled; }
		void SetCollisionEnabled(bool value) noexcept { _collisionEnabled = value; MarkChanged(); }

	private:
		ZNPROPERTY() TResourcePtr<ResPlacedInstances> _placed{ nullptr };
		/** 品質 tier(0..2)。個体フラグの tier がこれ以下の個体を描く(essential は常に描く)。 */
		ZNPROPERTY() int32_t _qualityTier{ 2 };
		ZNPROPERTY() float _cullDistance{ 0.0f };
		ZNPROPERTY() float _fadeWidth{ 10.0f };
		ZNPROPERTY() float _impostorDistance{ 0.0f };
		ZNPROPERTY() float _impostorFadeWidth{ 10.0f };
		/** collision=Static の型を Jolt へ登録する(PIE で岩に乗れる)。 */
		ZNPROPERTY() bool _collisionEnabled{ true };
	};
}
