#pragma once
#include "ColliderComponent.h"

namespace zen
{
	// 球コライダー(ローカル半径)。
	ZNCLASS(AddComponentMenu = "Physics/Sphere Collider")
	class ZNENGINE_API SphereColliderComponent : public ColliderComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] float GetRadius() const noexcept { return _radius; }
		void SetRadius(float radius) noexcept { _radius = radius; MarkChanged(); }

	private:
		ZNPROPERTY()
		float _radius{ 0.5f };
	};
}
