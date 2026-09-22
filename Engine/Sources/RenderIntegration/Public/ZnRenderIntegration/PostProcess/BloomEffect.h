#pragma once
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/PostProcess/BloomParams.h>

namespace zen
{
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Rendering/Post Process/Bloom")
	class ZNRENDERINTEGRATION_API BloomEffect final : public PostProcessEffectComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const BloomParams& Params() const noexcept { return _params; }
		void SetParams(const BloomParams& params) noexcept { _params = params; MarkChanged(); }

		[[nodiscard]] int32_t ParamsSlot() const noexcept override { return PostProcessRegistry::Get().SlotOf<BloomParams>(); }
		void ApplyTo(PostProcessSnapshot& layer) const override { layer.Edit<BloomParams>([this](BloomParams& params) { params = _params; }); }

	private:
		ZNPROPERTY() BloomParams _params{};
	};
}
