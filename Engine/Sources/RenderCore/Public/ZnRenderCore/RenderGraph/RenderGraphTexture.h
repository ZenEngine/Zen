#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnCore/Memory/RefCountPtr.h>

namespace zen
{
	class RenderGraphTexture final
	{
	public:
		using Desc = rhi::TextureDesc;

		void Create(/*rhi::Device& device, const Desc& desc*/);

	private:
		TRefCountPtr<rhi::Texture> _texture;
	};
}