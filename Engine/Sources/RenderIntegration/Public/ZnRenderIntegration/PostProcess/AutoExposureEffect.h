#pragma once
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/PostProcess/AutoExposureParams.h>

namespace zen
{
	ZNCLASS(DisallowMultiple)
	class ZNRENDERINTEGRATION_API AutoExposureEffect final : public PostProcessEffectComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const AutoExposureParams& Params() const noexcept { return _params; }
		void SetParams(const AutoExposureParams& params) noexcept { _params = params; MarkChanged(); }

	private:
		ZNPROPERTY() AutoExposureParams _params{};
	};
}
