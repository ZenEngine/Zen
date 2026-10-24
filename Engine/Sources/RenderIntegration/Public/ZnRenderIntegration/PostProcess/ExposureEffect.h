#pragma once
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>

namespace zen
{
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Rendering/Post Process/Exposure")
	class ZNRENDERINTEGRATION_API ExposureEffect final : public PostProcessEffectComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const ExposureParams& Params() const noexcept { return _params; }
		void SetParams(const ExposureParams& params) noexcept { _params = params; MarkChanged(); }

		[[nodiscard]] int32_t ParamsSlot() const noexcept override { return PostProcessRegistry::Get().SlotOf<ExposureParams>(); }
		void ApplyTo(PostProcessSnapshot& layer) const override { layer.Edit<ExposureParams>([this](ExposureParams& params) { params = _params; }); }

	private:
		ZNPROPERTY() ExposureParams _params{};
	};
}
