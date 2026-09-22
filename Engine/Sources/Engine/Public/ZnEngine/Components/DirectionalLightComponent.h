#pragma once
#include "LightComponent.h"

namespace zen
{
	// 平行光源(太陽光)。
	ZNCLASS(AddComponentMenu = "Rendering/Light/Directional Light")
	class ZNENGINE_API DirectionalLightComponent : public LightComponent
	{
		ZEN_REFLECT_BODY()
	public:
		// 既定 ~10万 lux(快晴日中の太陽照度)。intensity は lux(照度)。
		DirectionalLightComponent() { _intensity = 100000.0f; }

		[[nodiscard]] LightKind GetLightKind() const noexcept override { return LightKind::Directional; }

		// 光源円盤の角半径(度)。鏡面ハイライトを実際の太陽円盤の大きさへ広げる(球面光源と同じ代表方向 + エネルギー正規化)。
		// 0 = 点方向。既定 = 実太陽(視直径 0.533° の半分)。
		void SetAngularRadiusDegrees(float degrees) noexcept { _angularRadiusDegrees = degrees; MarkChanged(); }
		[[nodiscard]] float GetAngularRadiusDegrees() const noexcept { return _angularRadiusDegrees; }

	private:
		ZNPROPERTY(Keyable)
		float _angularRadiusDegrees{ 0.2665f };
	};
}
