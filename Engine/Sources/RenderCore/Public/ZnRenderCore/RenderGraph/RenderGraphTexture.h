#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnCore/Memory/RefCountPtr.h>

namespace zen
{
	class RenderGraphTexture final
	{
	public:
		struct Desc 
		{
			uint32_t width{ 1 };
			uint32_t height{ 1 };
			uint16_t depthOrArraySize{ 1 };
			uint8_t numMipLevels{ 1 };
			uint8_t numSamples{ 1 };
			rhi::TextureFormat format{};
		};

		void create(const RenderGraphTexture::Desc& desc, void*)
		{

		}

	private:
		TRefCountPtr<rhi::Texture> _texture;
	};
}