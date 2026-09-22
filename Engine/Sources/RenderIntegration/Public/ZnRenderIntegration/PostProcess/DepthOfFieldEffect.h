#pragma once
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/PostProcess/DepthOfFieldParams.h>

namespace zen
{
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Rendering/Post Process/Depth of Field")
	class ZNRENDERINTEGRATION_API DepthOfFieldEffect final : public PostProcessEffectComponent
	{
		ZEN_REFLECT_BODY()
	public:
		/** 付けたら効く: Params の中立値は amount 0(= 積まない)なので、Effect の既定は amount 1 を主張する(Unity の override 既定と同じ)。 */
		DepthOfFieldEffect() noexcept { _params.override_amount = true; _params.amount = 1.0f; }

		[[nodiscard]] const DepthOfFieldParams& Params() const noexcept { return _params; }
		void SetParams(const DepthOfFieldParams& params) noexcept { _params = params; MarkChanged(); }

		[[nodiscard]] int32_t ParamsSlot() const noexcept override { return PostProcessRegistry::Get().SlotOf<DepthOfFieldParams>(); }
		void ApplyTo(PostProcessSnapshot& layer) const override { layer.Edit<DepthOfFieldParams>([this](DepthOfFieldParams& params) { params = _params; }); }

	private:
		ZNPROPERTY() DepthOfFieldParams _params{};
	};
}
