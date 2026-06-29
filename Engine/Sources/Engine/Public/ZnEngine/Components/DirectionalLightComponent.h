#pragma once
#include "LightComponent.h"

namespace zen
{
	// 平行光源(太陽光)。向きは SpatialComponent の回転で表す(位置は無視)。
	ZNCLASS()
	class DirectionalLightComponent : public LightComponent
	{
		ZEN_REFLECT_BODY();
	public:
		[[nodiscard]] LightKind GetLightKind() const noexcept override { return LightKind::Directional; }
	};
}
