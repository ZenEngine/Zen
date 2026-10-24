#pragma once
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/PostProcess/ColorGradingParams.h>

namespace zen
{
	/** カラーグレーディング(ホワイトバランス・Lift / Gamma / Gain / Offset のホイール・コントラスト・彩度・色相。Docs/Design/ColorGrading.md) */
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Rendering/Post Process/Color Grading")
	class ZNRENDERINTEGRATION_API ColorGradingEffect final : public PostProcessEffectComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const ColorGradingParams& Params() const noexcept { return _params; }
		void SetParams(const ColorGradingParams& params) noexcept { _params = params; MarkChanged(); }

		[[nodiscard]] int32_t ParamsSlot() const noexcept override { return PostProcessRegistry::Get().SlotOf<ColorGradingParams>(); }
		void ApplyTo(PostProcessSnapshot& layer) const override { layer.Edit<ColorGradingParams>([this](ColorGradingParams& params) { params = _params; }); }

	private:
		ZNPROPERTY() ColorGradingParams _params{};
	};
}
