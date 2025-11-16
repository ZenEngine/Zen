#pragma once
#include <ZnMinimalCore/CoreTypes.h>
//#include <type_traits>

namespace zen
{

	enum class TextureDownscaleOptions : uint8_t
	{
		Default,
		SimpleAverage,
		Sharpen0,
		Sharpen1,
		Sharpen2,
		Sharpen3,
		Sharpen4,
		Sharpen5,
		Sharpen6,
		Sharpen7,
		Sharpen8,
		Sharpen9,
		Sharpen10,
	};
	
	struct TextureCookSettings
	{
		uint32_t sRgb : 1 = false;
	};

	//inline void GetHoge(float& outSharpen, uint32_t& outKernelSize)
	//{
	//	using TextureDownscaleUnderlyingT = std::underlying_type_t<TextureDownscaleOptions>;
	//	TextureDownscaleUnderlyingT downscaleOptions{};

	//	outKernelSize = 2;
	//	outSharpen = 0.0f;
	//	if (downscaleOptions >= static_cast<TextureDownscaleUnderlyingT>(TextureDownscaleOptions::Sharpen0)
	//		 && downscaleOptions <= static_cast<TextureDownscaleUnderlyingT>(TextureDownscaleOptions::Sharpen10))
	//	{
	//		outSharpen = downscaleOptions - static_cast<TextureDownscaleUnderlyingT>(TextureDownscaleOptions::Sharpen0) * 0.2f;
	//		outKernelSize = 8;
	//	}
	//}
}