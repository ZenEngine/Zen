#pragma once

namespace zen
{
	class Image;
	class TextureCompressorNvtt
	{
	public:
		void CompressImage(const Image& image);
	};
}