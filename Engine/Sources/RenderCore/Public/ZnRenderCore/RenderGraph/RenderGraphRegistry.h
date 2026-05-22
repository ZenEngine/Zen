#pragma once
#include "Details/RenderGraphResource.h"
#include "RenderGraphHandle.h"
#include <ZnRhi/Rhi.h>

namespace zen
{
	class RenderGraph;
	class RenderGraphRegistry
	{
	public:
		RenderGraphRegistry(RenderGraph& renderGraph);

		RenderGraphRegistry(const RenderGraphRegistry&) = delete;
		RenderGraphRegistry& operator=(const RenderGraphRegistry&) = delete;

		template<RenderGraphResourceConcept T>
		const T& GetRenderGraphResource(RenderGraphHandle<T> handle);

		[[nodiscard]] TRefCountPtr<rhi::Texture> GetTexture(RenderGraphHandle<RenderGraphTexture> handle) const;

	private:
		RenderGraphVirtualResource& GetRenderGraphResource(RenderGraphHandleBase handle) const;
		RenderGraph& _renderGraph;
	};

	template<RenderGraphResourceConcept T>
	inline const T& RenderGraphRegistry::GetRenderGraphResource(RenderGraphHandle<T> handle)
	{
		return static_cast<const T&>(GetRenderGraphResource(handle));
	}
}