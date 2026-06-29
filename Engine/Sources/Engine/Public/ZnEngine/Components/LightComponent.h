#pragma once
#include <ZnEngine/Entity/SpatialComponent.h>
#include <ZnCore/Math/Color.h>

namespace zen
{
	// ライト種別(GPU 収集時の分岐。RTTI 非依存の判別子)。GpuLightType と値を揃える。
	enum class LightKind : uint32_t
	{
		Directional = 0,
		Point = 1,
	};

	// ライトの基底。transform(向き=回転)は SpatialComponent から継承する。
	// 具象は DirectionalLightComponent / PointLightComponent。
	ZNCLASS()
	class LightComponent : public SpatialComponent
	{
		ZEN_REFLECT_BODY();
	public:
		[[nodiscard]] LightComponent* AsLight() noexcept override { return this; }

		// 種別(派生が上書き)。既定は Directional。
		[[nodiscard]] virtual LightKind GetLightKind() const noexcept { return LightKind::Directional; }

		void SetColor(const LinearColor& color) noexcept { _color = color; }
		[[nodiscard]] const LinearColor& GetColor() const noexcept { return _color; }

		void SetIntensity(float intensity) noexcept { _intensity = intensity; }
		[[nodiscard]] float GetIntensity() const noexcept { return _intensity; }

	protected:
		ZNPROPERTY()
		LinearColor _color{ 1.0f, 1.0f, 1.0f, 1.0f };

		ZNPROPERTY()
		float _intensity{ 1.0f };
	};
}
