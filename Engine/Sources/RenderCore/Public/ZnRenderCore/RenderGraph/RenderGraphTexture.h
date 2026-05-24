#pragma once
#include "RenderGraphHandle.h"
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
			uint8_t mipLevels{ 1 };
			rhi::TextureFormat format{ rhi::TextureFormat::Undefined };
		};
	};

	inline constexpr RenderGraphTexture::Desc Translate(const rhi::TextureDesc& desc)
	{
		return RenderGraphTexture::Desc
		{
			.width = desc.width,
			.height = desc.height
		};
	}

	using RenderGraphTextureHandle = RenderGraphHandle<RenderGraphTexture>;
}