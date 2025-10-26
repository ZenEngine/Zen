#pragma once
#include "TextureCookSettings.h"

namespace zen
{
	class Image;
	class TextureCompressorBcN
	{
	public:
		void CompressImage(const Image& image, const TextureCookSettings& cookSettings);
	};
}