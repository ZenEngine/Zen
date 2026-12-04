// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnRenderer/PostProcess/BloomParams.h>
#include <ZnRenderer/PostProcess/ChromaticAberrationParams.h>
#include <ZnRenderer/PostProcess/ColorGradingParams.h>
#include <ZnRenderer/PostProcess/DepthOfFieldParams.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/LocalExposureParams.h>
#include <ZnRenderer/PostProcess/MotionBlurParams.h>
#include <ZnRenderer/PostProcess/TonemapParams.h>
#include <ZnRenderer/PostProcess/VignetteParams.h>

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(BloomParams)
	ZEN_REFLECT_BITFIELD_FLAGS(override_strength, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_radius, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_FIELD(karisAverage)
	ZEN_REFLECT_FIELD(strength)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(strength, u8"override_strength")
	ZEN_REFLECT_FIELD(radius)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(radius, u8"override_radius")
	ZEN_REFLECT_FIELD(maxMipCount)
ZEN_END_REFLECT(BloomParams)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(ChromaticAberrationParams)
	ZEN_REFLECT_BITFIELD_FLAGS(override_intensity, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_startOffset, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_FIELD(intensity)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(intensity, u8"override_intensity")
	ZEN_REFLECT_FIELD(startOffset)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(startOffset, u8"override_startOffset")
ZEN_END_REFLECT(ChromaticAberrationParams)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(ColorGradingParams)
	ZEN_REFLECT_BITFIELD_FLAGS(override_temperature, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_tint, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_lift, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_gamma, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_gain, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_offset, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_contrast, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_pivot, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_saturation, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_hue, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_FIELD(temperature)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(temperature, u8"override_temperature")
	ZEN_REFLECT_FIELD(tint)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(tint, u8"override_tint")
	ZEN_REFLECT_FIELD(lift)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(lift, u8"override_lift")
	ZEN_REFLECT_FIELD_EDITOR_META(lift, u8"ColorGradingMode", u8"Lift")
	ZEN_REFLECT_FIELD(gamma)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(gamma, u8"override_gamma")
	ZEN_REFLECT_FIELD_EDITOR_META(gamma, u8"ColorGradingMode", u8"Gamma")
	ZEN_REFLECT_FIELD(gain)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(gain, u8"override_gain")
	ZEN_REFLECT_FIELD_EDITOR_META(gain, u8"ColorGradingMode", u8"Gain")
	ZEN_REFLECT_FIELD(offset)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(offset, u8"override_offset")
	ZEN_REFLECT_FIELD_EDITOR_META(offset, u8"ColorGradingMode", u8"Offset")
	ZEN_REFLECT_FIELD(contrast)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(contrast, u8"override_contrast")
	ZEN_REFLECT_FIELD(pivot)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(pivot, u8"override_pivot")
	ZEN_REFLECT_FIELD(saturation)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(saturation, u8"override_saturation")
	ZEN_REFLECT_FIELD(hue)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(hue, u8"override_hue")
ZEN_END_REFLECT(ColorGradingParams)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(DepthOfFieldParams)
	ZEN_REFLECT_BITFIELD_FLAGS(override_amount, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_focusDistance, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_fStop, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_bladeCount, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_bladeRotation, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_vignetteStrength, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_scatterThreshold, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_FIELD(amount)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(amount, u8"override_amount")
	ZEN_REFLECT_FIELD(focusDistance)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(focusDistance, u8"override_focusDistance")
	ZEN_REFLECT_FIELD(fStop)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(fStop, u8"override_fStop")
	ZEN_REFLECT_FIELD(focalLengthMm)
	ZEN_REFLECT_FIELD(sensorWidthMm)
	ZEN_REFLECT_FIELD(maxCocPixels)
	ZEN_REFLECT_FIELD(bladeCount)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(bladeCount, u8"override_bladeCount")
	ZEN_REFLECT_FIELD(bladeRotation)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(bladeRotation, u8"override_bladeRotation")
	ZEN_REFLECT_FIELD(vignetteStrength)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(vignetteStrength, u8"override_vignetteStrength")
	ZEN_REFLECT_FIELD(scatterThreshold)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(scatterThreshold, u8"override_scatterThreshold")
	ZEN_REFLECT_FIELD(temporalBlend)
ZEN_END_REFLECT(DepthOfFieldParams)
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::ExposureMode, ExposureMode)
	ZEN_REFLECT_ENUM_VALUE(Auto)
	ZEN_REFLECT_ENUM_VALUE(Manual)
ZEN_END_REFLECT_ENUM(::zen::ExposureMode)

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(ExposureParams)
	ZEN_REFLECT_BITFIELD_FLAGS(override_mode, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_manualEV100, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_compensationEV, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_minEv100, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_maxEv100, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_speedUp, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_speedDown, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_lowPercentile, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_highPercentile, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_FIELD(mode)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(mode, u8"override_mode")
	ZEN_REFLECT_FIELD(manualEV100)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(manualEV100, u8"override_manualEV100")
	ZEN_REFLECT_FIELD(compensationEV)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(compensationEV, u8"override_compensationEV")
	ZEN_REFLECT_FIELD(minEv100)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(minEv100, u8"override_minEv100")
	ZEN_REFLECT_FIELD(maxEv100)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(maxEv100, u8"override_maxEv100")
	ZEN_REFLECT_FIELD(speedUp)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(speedUp, u8"override_speedUp")
	ZEN_REFLECT_FIELD(speedDown)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(speedDown, u8"override_speedDown")
	ZEN_REFLECT_FIELD(lowPercentile)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(lowPercentile, u8"override_lowPercentile")
	ZEN_REFLECT_FIELD(highPercentile)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(highPercentile, u8"override_highPercentile")
	ZEN_REFLECT_FIELD(minLogLuminance)
	ZEN_REFLECT_FIELD(logLuminanceRange)
	ZEN_REFLECT_FIELD(middleGray)
ZEN_END_REFLECT(ExposureParams)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(LocalExposureParams)
	ZEN_REFLECT_BITFIELD_FLAGS(override_strength, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_shadowContrast, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_highlightContrast, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_maxBrightenEV, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_maxDarkenEV, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_softMix, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_FIELD(strength)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(strength, u8"override_strength")
	ZEN_REFLECT_FIELD(shadowContrast)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(shadowContrast, u8"override_shadowContrast")
	ZEN_REFLECT_FIELD(highlightContrast)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(highlightContrast, u8"override_highlightContrast")
	ZEN_REFLECT_FIELD(maxBrightenEV)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(maxBrightenEV, u8"override_maxBrightenEV")
	ZEN_REFLECT_FIELD(maxDarkenEV)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(maxDarkenEV, u8"override_maxDarkenEV")
	ZEN_REFLECT_FIELD(softMix)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(softMix, u8"override_softMix")
ZEN_END_REFLECT(LocalExposureParams)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(MotionBlurParams)
	ZEN_REFLECT_BITFIELD_FLAGS(override_amount, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_shutterFraction, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_FIELD(amount)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(amount, u8"override_amount")
	ZEN_REFLECT_FIELD(shutterFraction)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(shutterFraction, u8"override_shutterFraction")
	ZEN_REFLECT_FIELD(maxRadiusPixels)
	ZEN_REFLECT_FIELD(sampleCount)
ZEN_END_REFLECT(MotionBlurParams)
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::TonemapOperator, TonemapOperator)
	ZEN_REFLECT_ENUM_VALUE(Gt)
	ZEN_REFLECT_ENUM_VALUE(Aces2)
	ZEN_REFLECT_ENUM_VALUE(Ucs)
ZEN_END_REFLECT_ENUM(::zen::TonemapOperator)

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(TonemapParams)
	ZEN_REFLECT_BITFIELD_FLAGS(override_tonemapOperator, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_FIELD(tonemapOperator)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(tonemapOperator, u8"override_tonemapOperator")
ZEN_END_REFLECT(TonemapParams)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(VignetteParams)
	ZEN_REFLECT_BITFIELD_FLAGS(override_intensity, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_size, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_feather, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_BITFIELD_FLAGS(override_roundness, ::zen::ReflectedFieldFlags::InlineEditConditionToggle)
	ZEN_REFLECT_FIELD(intensity)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(intensity, u8"override_intensity")
	ZEN_REFLECT_FIELD(size)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(size, u8"override_size")
	ZEN_REFLECT_FIELD(feather)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(feather, u8"override_feather")
	ZEN_REFLECT_FIELD(roundness)
	ZEN_REFLECT_FIELD_EDIT_CONDITION(roundness, u8"override_roundness")
ZEN_END_REFLECT(VignetteParams)
}
