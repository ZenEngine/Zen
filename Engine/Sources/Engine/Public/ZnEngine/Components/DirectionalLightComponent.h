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
		[[nodiscard]] LightKind GetLightKind() const noexcept override { return LightKind::Directional; }
	};
}
