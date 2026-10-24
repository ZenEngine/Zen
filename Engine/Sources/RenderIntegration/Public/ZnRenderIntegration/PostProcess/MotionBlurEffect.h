#pragma once
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/PostProcess/MotionBlurParams.h>

namespace zen
{
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Rendering/Post Process/Motion Blur")
	class ZNRENDERINTEGRATION_API MotionBlurEffect final : public PostProcessEffectComponent
	{
		ZEN_REFLECT_BODY()
	public:
		/** 付けたら効く: Params の中立値は amount 0(= 積まない)なので、Effect の既定は amount 1 を主張する。 */
		MotionBlurEffect() noexcept { _params.override_amount = true; _params.amount = 1.0f; }

		[[nodiscard]] const MotionBlurParams& Params() const noexcept { return _params; }
		void SetParams(const MotionBlurParams& params) noexcept { _params = params; MarkChanged(); }

		[[nodiscard]] int32_t ParamsSlot() const noexcept override { return PostProcessRegistry::Get().SlotOf<MotionBlurParams>(); }
		void ApplyTo(PostProcessSnapshot& layer) const override { layer.Edit<MotionBlurParams>([this](MotionBlurParams& params) { params = _params; }); }

	private:
		ZNPROPERTY() MotionBlurParams _params{};
	};
}
