#pragma once
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/PostProcess/BloomParams.h>

namespace zen
{
	ZNCLASS(DisallowMultiple)
	class ZNRENDERINTEGRATION_API BloomEffect final : public PostProcessEffectComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const BloomParams& Params() const noexcept { return _params; }
		void SetParams(const BloomParams& params) noexcept { _params = params; MarkChanged(); }

	private:
		ZNPROPERTY() BloomParams _params{};
	};
}
