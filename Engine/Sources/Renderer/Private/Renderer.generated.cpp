// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnRenderer/PostProcess/AutoExposureParams.h>
#include <ZnRenderer/PostProcess/BloomParams.h>
#include <ZnRenderer/PostProcess/DepthOfFieldParams.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/MotionBlurParams.h>
#include <ZnRenderer/PostProcess/TonemapParams.h>

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(AutoExposureParams)
	ZEN_REFLECT_BITFIELD(override_speedUp)
	ZEN_REFLECT_BITFIELD(override_speedDown)
	ZEN_REFLECT_BITFIELD(override_exposureCompensation)
	ZEN_REFLECT_BITFIELD(override_lowPercentile)
	ZEN_REFLECT_BITFIELD(override_highPercentile)
	ZEN_REFLECT_BITFIELD(override_minEv100)
	ZEN_REFLECT_BITFIELD(override_maxEv100)
	ZEN_REFLECT_FIELD(minLogLuminance)
	ZEN_REFLECT_FIELD(logLuminanceRange)
	ZEN_REFLECT_FIELD(speedUp)
	ZEN_REFLECT_FIELD(speedDown)
	ZEN_REFLECT_FIELD(exposureCompensation)
	ZEN_REFLECT_FIELD(lowPercentile)
	ZEN_REFLECT_FIELD(highPercentile)
	ZEN_REFLECT_FIELD(minEv100)
	ZEN_REFLECT_FIELD(maxEv100)
	ZEN_REFLECT_FIELD(middleGray)
ZEN_END_REFLECT(AutoExposureParams)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(BloomParams)
	ZEN_REFLECT_BITFIELD(override_strength)
	ZEN_REFLECT_BITFIELD(override_radius)
	ZEN_REFLECT_FIELD(karisAverage)
	ZEN_REFLECT_FIELD(strength)
	ZEN_REFLECT_FIELD(radius)
	ZEN_REFLECT_FIELD(maxMipCount)
ZEN_END_REFLECT(BloomParams)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(DepthOfFieldParams)
	ZEN_REFLECT_BITFIELD(override_enabled)
	ZEN_REFLECT_BITFIELD(override_focusDistance)
	ZEN_REFLECT_BITFIELD(override_fStop)
	ZEN_REFLECT_BITFIELD(override_bladeCount)
	ZEN_REFLECT_BITFIELD(override_bladeRotation)
	ZEN_REFLECT_BITFIELD(override_vignetteStrength)
	ZEN_REFLECT_BITFIELD(override_scatterThreshold)
	ZEN_REFLECT_FIELD(enabled)
	ZEN_REFLECT_FIELD(focusDistance)
	ZEN_REFLECT_FIELD(fStop)
	ZEN_REFLECT_FIELD(focalLengthMm)
	ZEN_REFLECT_FIELD(sensorWidthMm)
	ZEN_REFLECT_FIELD(maxCocPixels)
	ZEN_REFLECT_FIELD(bladeCount)
	ZEN_REFLECT_FIELD(bladeRotation)
	ZEN_REFLECT_FIELD(vignetteStrength)
	ZEN_REFLECT_FIELD(scatterThreshold)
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
	ZEN_REFLECT_BITFIELD(override_mode)
	ZEN_REFLECT_BITFIELD(override_manualEV100)
	ZEN_REFLECT_FIELD(mode)
	ZEN_REFLECT_FIELD(manualEV100)
ZEN_END_REFLECT(ExposureParams)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(MotionBlurParams)
	ZEN_REFLECT_BITFIELD(override_enabled)
	ZEN_REFLECT_BITFIELD(override_shutterFraction)
	ZEN_REFLECT_FIELD(enabled)
	ZEN_REFLECT_FIELD(shutterFraction)
	ZEN_REFLECT_FIELD(maxRadiusPixels)
	ZEN_REFLECT_FIELD(sampleCount)
ZEN_END_REFLECT(MotionBlurParams)
}

namespace zen
{
ZEN_BEGIN_REFLECT_STRUCT(TonemapParams)
	ZEN_REFLECT_FIELD(exposure)
ZEN_END_REFLECT(TonemapParams)
}
