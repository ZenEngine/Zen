#pragma once
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/PostProcess/VignetteParams.h>

namespace zen
{
	/** ビネット(画面の周辺を暗くする。Docs/Design/ColorGrading.md) */
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Rendering/Post Process/Vignette")
	class ZNRENDERINTEGRATION_API VignetteEffect final : public PostProcessEffectComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const VignetteParams& Params() const noexcept { return _params; }
		void SetParams(const VignetteParams& params) noexcept { _params = params; MarkChanged(); }

		[[nodiscard]] int32_t ParamsSlot() const noexcept override { return PostProcessRegistry::Get().SlotOf<VignetteParams>(); }
		void ApplyTo(PostProcessSnapshot& layer) const override { layer.Edit<VignetteParams>([this](VignetteParams& params) { params = _params; }); }

	private:
		ZNPROPERTY() VignetteParams _params{};
	};
}
