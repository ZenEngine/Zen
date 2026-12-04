// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnRenderIntegration/PostProcess/BloomEffect.h>
#include <ZnRenderIntegration/PostProcess/ChromaticAberrationEffect.h>
#include <ZnRenderIntegration/PostProcess/ColorGradingEffect.h>
#include <ZnRenderIntegration/PostProcess/DepthOfFieldEffect.h>
#include <ZnRenderIntegration/PostProcess/ExposureEffect.h>
#include <ZnRenderIntegration/PostProcess/LocalExposureEffect.h>
#include <ZnRenderIntegration/PostProcess/MotionBlurEffect.h>
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderIntegration/PostProcess/TonemapEffect.h>
#include <ZnRenderIntegration/PostProcess/VignetteEffect.h>

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(BloomEffect)
	ZEN_REFLECT_SUPER(PostProcessEffectComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Post Process/Bloom")
	ZEN_REFLECT_FIELD(_params)
	ZEN_REFLECT_FIELD_SETTER(_params, SetParams)
ZEN_END_REFLECT(BloomEffect)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ChromaticAberrationEffect)
	ZEN_REFLECT_SUPER(PostProcessEffectComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Post Process/Chromatic Aberration")
	ZEN_REFLECT_FIELD(_params)
	ZEN_REFLECT_FIELD_SETTER(_params, SetParams)
ZEN_END_REFLECT(ChromaticAberrationEffect)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ColorGradingEffect)
	ZEN_REFLECT_SUPER(PostProcessEffectComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Post Process/Color Grading")
	ZEN_REFLECT_FIELD(_params)
	ZEN_REFLECT_FIELD_SETTER(_params, SetParams)
ZEN_END_REFLECT(ColorGradingEffect)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(DepthOfFieldEffect)
	ZEN_REFLECT_SUPER(PostProcessEffectComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Post Process/Depth of Field")
	ZEN_REFLECT_FIELD(_params)
	ZEN_REFLECT_FIELD_SETTER(_params, SetParams)
ZEN_END_REFLECT(DepthOfFieldEffect)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ExposureEffect)
	ZEN_REFLECT_SUPER(PostProcessEffectComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Post Process/Exposure")
	ZEN_REFLECT_FIELD(_params)
	ZEN_REFLECT_FIELD_SETTER(_params, SetParams)
ZEN_END_REFLECT(ExposureEffect)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(LocalExposureEffect)
	ZEN_REFLECT_SUPER(PostProcessEffectComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Post Process/Local Exposure")
	ZEN_REFLECT_FIELD(_params)
	ZEN_REFLECT_FIELD_SETTER(_params, SetParams)
ZEN_END_REFLECT(LocalExposureEffect)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(MotionBlurEffect)
	ZEN_REFLECT_SUPER(PostProcessEffectComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Post Process/Motion Blur")
	ZEN_REFLECT_FIELD(_params)
	ZEN_REFLECT_FIELD_SETTER(_params, SetParams)
ZEN_END_REFLECT(MotionBlurEffect)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(PostProcessEffectComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_FIELD(_active)
	ZEN_REFLECT_FIELD_SETTER(_active, SetActive)
ZEN_END_REFLECT(PostProcessEffectComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(TonemapEffect)
	ZEN_REFLECT_SUPER(PostProcessEffectComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Post Process/Tonemap")
	ZEN_REFLECT_FIELD(_params)
	ZEN_REFLECT_FIELD_SETTER(_params, SetParams)
ZEN_END_REFLECT(TonemapEffect)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(VignetteEffect)
	ZEN_REFLECT_SUPER(PostProcessEffectComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Rendering/Post Process/Vignette")
	ZEN_REFLECT_FIELD(_params)
	ZEN_REFLECT_FIELD_SETTER(_params, SetParams)
ZEN_END_REFLECT(VignetteEffect)
}
