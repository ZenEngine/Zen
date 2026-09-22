// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnRenderIntegration/PostProcess/AutoExposureEffect.h>
#include <ZnRenderIntegration/PostProcess/BloomEffect.h>
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(AutoExposureEffect)
	ZEN_REFLECT_SUPER(PostProcessEffectComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_FIELD(_params)
	ZEN_REFLECT_FIELD_SETTER(_params, SetParams)
ZEN_END_REFLECT(AutoExposureEffect)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(BloomEffect)
	ZEN_REFLECT_SUPER(PostProcessEffectComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_FIELD(_params)
	ZEN_REFLECT_FIELD_SETTER(_params, SetParams)
ZEN_END_REFLECT(BloomEffect)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(PostProcessEffectComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_FIELD(_active)
	ZEN_REFLECT_FIELD_SETTER(_active, SetActive)
ZEN_END_REFLECT(PostProcessEffectComponent)
}
