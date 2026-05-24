#pragma once
#include "RenderGraphResource.h"
#include "RenderGraphHandle.h"
#include <ZnRhi/Rhi.h>

namespace zen
{
	class RenderGraph;
	class RenderGraphPass;

	class RenderGraphRegistry
	{
	public:
		RenderGraphRegistry(RenderGraph& renderGraph, RenderGraphPass& pass);

		RenderGraphRegistry(const RenderGraphRegistry&) = delete;
		RenderGraphRegistry& operator=(const RenderGraphRegistry&) = delete;

		template<typename T>
		const T& GetRenderGraphResource(RenderGraphHandle<T> handle);

		[[nodiscard]] TRefCountPtr<rhi::Texture> GetTexture(RenderGraphTextureHandle handle) const;

	private:
		RenderGraphResource& GetRenderGraphResource(RenderGraphHandleBase handle) const;
		RenderGraph& _renderGraph;
		RenderGraphPass& _pass;
	};

	template<typename T>
	inline const T& RenderGraphRegistry::GetRenderGraphResource(RenderGraphHandle<T> handle)
	{
		return static_cast<const T&>(GetRenderGraphResource(handle));
	}
}