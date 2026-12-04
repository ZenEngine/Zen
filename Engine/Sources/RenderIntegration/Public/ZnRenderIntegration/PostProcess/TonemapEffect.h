#pragma once
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/PostProcess/TonemapParams.h>

namespace zen
{
	/** トーンマップ(演算子の選択。Docs/Design/HdrOutput.md §4) */
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Rendering/Post Process/Tonemap")
	class ZNRENDERINTEGRATION_API TonemapEffect final : public PostProcessEffectComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const TonemapParams& Params() const noexcept { return _params; }
		void SetParams(const TonemapParams& params) noexcept { _params = params; MarkChanged(); }

		[[nodiscard]] int32_t ParamsSlot() const noexcept override { return PostProcessRegistry::Get().SlotOf<TonemapParams>(); }
		void ApplyTo(PostProcessSnapshot& layer) const override { layer.Edit<TonemapParams>([this](TonemapParams& params) { params = _params; }); }

	private:
		ZNPROPERTY() TonemapParams _params{};
	};
}
