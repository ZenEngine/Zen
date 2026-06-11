#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	RenderGraphRegistry::RenderGraphRegistry(RenderGraph& renderGraph, RenderGraphPass& pass)
		: _renderGraph{ renderGraph }
		, _pass{ pass }
	{}

	rhi::TextureHandle RenderGraphRegistry::GetTexture(RenderGraphTextureHandle handle) const
	{
		// & virtualResource{ GetRenderGraphResource(handle) };
		// virtualResource.GetTexture(); みたいにして、VirtualResourceから実際のリソースを取得することができるようになるはず。
		return {};
	}

	RenderGraphResource& RenderGraphRegistry::GetRenderGraphResource(RenderGraphHandleBase handle) const
	{
		RenderGraphResource* const resource = _renderGraph.GetResource(handle);

		// @TODO: Passで実際に使えるかValidateする。

		return *resource;
	}
}