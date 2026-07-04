#pragma once
#include "LightComponent.h"

namespace zen
{
	// 点光源。
	ZNCLASS()
	class ZNENGINE_API PointLightComponent : public LightComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] LightKind GetLightKind() const noexcept override { return LightKind::Point; }

		void SetAttenuationRadius(float radius) noexcept { _attenuationRadius = radius; }
		[[nodiscard]] float GetAttenuationRadius() const noexcept { return _attenuationRadius; }

	private:
		ZNPROPERTY()
		float _attenuationRadius{ 10.0f };
	};
}
