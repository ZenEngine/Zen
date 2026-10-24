#pragma once
#include "LightComponent.h"

namespace zen
{
	// スポットライト(点光源 + 円錐)。向きは sibling TransformComponent の回転(forward=-Z)。
	ZNCLASS(AddComponentMenu = "Rendering/Light/Spot Light")
	class ZNENGINE_API SpotLightComponent : public LightComponent
	{
		ZEN_REFLECT_BODY()
	public:
		// 既定 100 cd(点光源と同じ光度単位)。intensity は cd(カンデラ=光度)。
		SpotLightComponent() { _intensity = 100.0f; }

		[[nodiscard]] LightKind GetLightKind() const noexcept override { return LightKind::Spot; }

		void SetAttenuationRadius(float radius) noexcept { _attenuationRadius = radius; MarkChanged(); }
		[[nodiscard]] float GetAttenuationRadius() const noexcept { return _attenuationRadius; }

		void SetInnerConeAngle(float degrees) noexcept { _innerConeAngle = degrees; MarkChanged(); }
		[[nodiscard]] float GetInnerConeAngle() const noexcept { return _innerConeAngle; }

		void SetOuterConeAngle(float degrees) noexcept { _outerConeAngle = degrees; MarkChanged(); }
		[[nodiscard]] float GetOuterConeAngle() const noexcept { return _outerConeAngle; }

		void SetSourceRadius(float radius) noexcept { _sourceRadius = radius; MarkChanged(); }
		[[nodiscard]] float GetSourceRadius() const noexcept { return _sourceRadius; }

	private:
		ZNPROPERTY(Keyable)
		float _attenuationRadius{ 10.0f };

		// 発光体の半径(m)。0 = 点光源。0 より大きいと鏡面ハイライトが球面積光源として広がる(PointLight と同じ規約)。
		ZNPROPERTY(Keyable)
		float _sourceRadius{ 0.0f };

		ZNPROPERTY(Keyable)
		float _innerConeAngle{ 15.0f }; // 内角(度)。ここまでは全光量。

		ZNPROPERTY(Keyable)
		float _outerConeAngle{ 25.0f }; // 外角(度)。内→外で減衰して 0。
	};
}
