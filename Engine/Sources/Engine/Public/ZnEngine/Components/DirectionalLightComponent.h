#pragma once
#include "LightComponent.h"

namespace zen
{
	// 平行光源(太陽光)。
	ZNCLASS()
	class ZNENGINE_API DirectionalLightComponent : public LightComponent
	{
		ZEN_REFLECT_BODY()
	public:
		// 既定 ~10万 lux(快晴日中の太陽照度)。intensity は lux(照度)。
		DirectionalLightComponent() { _intensity = 100000.0f; }

		[[nodiscard]] LightKind GetLightKind() const noexcept override { return LightKind::Directional; }
	};
}
