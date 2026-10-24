#pragma once
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/PostProcess/ChromaticAberrationParams.h>

namespace zen
{
	/** 色収差(画面の周辺で R と B をずらす。Docs/Design/ColorGrading.md) */
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Rendering/Post Process/Chromatic Aberration")
	class ZNRENDERINTEGRATION_API ChromaticAberrationEffect final : public PostProcessEffectComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const ChromaticAberrationParams& Params() const noexcept { return _params; }
		void SetParams(const ChromaticAberrationParams& params) noexcept { _params = params; MarkChanged(); }

		[[nodiscard]] int32_t ParamsSlot() const noexcept override { return PostProcessRegistry::Get().SlotOf<ChromaticAberrationParams>(); }
		void ApplyTo(PostProcessSnapshot& layer) const override { layer.Edit<ChromaticAberrationParams>([this](ChromaticAberrationParams& params) { params = _params; }); }

	private:
		ZNPROPERTY() ChromaticAberrationParams _params{};
	};
}
