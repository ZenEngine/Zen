#pragma once
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/PostProcess/LocalExposureParams.h>

namespace zen
{
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Rendering/Post Process/Local Exposure")
	class ZNRENDERINTEGRATION_API LocalExposureEffect final : public PostProcessEffectComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const LocalExposureParams& Params() const noexcept { return _params; }
		void SetParams(const LocalExposureParams& params) noexcept { _params = params; MarkChanged(); }

		[[nodiscard]] int32_t ParamsSlot() const noexcept override { return PostProcessRegistry::Get().SlotOf<LocalExposureParams>(); }
		void ApplyTo(PostProcessSnapshot& layer) const override { layer.Edit<LocalExposureParams>([this](LocalExposureParams& params) { params = _params; }); }

	private:
		ZNPROPERTY() LocalExposureParams _params{};
	};
}
