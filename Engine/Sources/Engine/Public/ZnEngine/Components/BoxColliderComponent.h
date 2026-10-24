#pragma once
#include "ColliderComponent.h"
#include <ZnCore/Math/Vector3.h>

namespace zen
{
	// 箱コライダー(ローカル半辺長)。
	ZNCLASS(AddComponentMenu = "Physics/Box Collider")
	class ZNENGINE_API BoxColliderComponent : public ColliderComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const Vector3f& GetHalfExtents() const noexcept { return _halfExtents; }
		void SetHalfExtents(const Vector3f& halfExtents) noexcept { _halfExtents = halfExtents; MarkChanged(); }

	private:
		ZNPROPERTY()
		Vector3f _halfExtents{ 0.5f, 0.5f, 0.5f };
	};
}
