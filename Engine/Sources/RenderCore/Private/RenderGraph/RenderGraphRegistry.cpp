#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	RenderGraphRegistry::RenderGraphRegistry(RenderGraph& renderGraph)
		: _renderGraph{ renderGraph }
	{}

	TRefCountPtr<rhi::Texture> RenderGraphRegistry::GetTexture(RenderGraphHandle<RenderGraphTexture> handle) const
	{
		// RenderGraphVirtualResource& virtualResource{ GetRenderGraphResource(handle) };
		// virtualResource.GetTexture(); みたいにして、VirtualResourceから実際のリソースを取得することができるようになるはず。
		return nullptr;
	}

	RenderGraphVirtualResource& RenderGraphRegistry::GetRenderGraphResource(RenderGraphHandleBase handle) const
	{
		RenderGraphVirtualResource* const resource = _renderGraph.GetResource(handle);

		// @TODO: Passで実際に使えるかValidateする。

		return *resource;
	}
}