#pragma once
#include "ColliderComponent.h"

namespace zen
{
	// カプセルコライダー(Y 軸沿い。全高 = 2 * (halfHeight + radius))。
	ZNCLASS(AddComponentMenu = "Physics/Capsule Collider")
	class ZNENGINE_API CapsuleColliderComponent : public ColliderComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] float GetRadius() const noexcept { return _radius; }
		void SetRadius(float radius) noexcept { _radius = radius; MarkChanged(); }

		[[nodiscard]] float GetHalfHeight() const noexcept { return _halfHeight; }
		void SetHalfHeight(float halfHeight) noexcept { _halfHeight = halfHeight; MarkChanged(); }

	private:
		ZNPROPERTY()
		float _radius{ 0.5f };

		// 円柱部の半分の高さ(半球キャップは含まない)。
		ZNPROPERTY()
		float _halfHeight{ 0.5f };
	};
}
