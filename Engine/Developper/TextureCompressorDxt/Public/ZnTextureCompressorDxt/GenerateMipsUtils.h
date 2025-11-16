#pragma once
#include <ZnMinimalCore/CoreTypes.h>
#include <vector>

namespace zen
{
	class Image;
	namespace GenerateMipsUtils
	{
		enum class MipFilter
		{
			SimpleAverage,
			Kaiser
		};

		void GenerateMipmaps(const Image& baseImage, uint32_t minMipSize, std::vector<Image>& outMipmaps);
	};
}