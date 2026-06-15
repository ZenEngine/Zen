#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include "RenderGraphHandle.h"
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;

	/**
	* パス実行時に仮想ハンドルを物理リソースへ解決するためのビュー。
	* Execute中(Devirtualize後)にのみ有効。
	*/
	class ZNRENDERCORE_API RenderGraphRegistry final
	{
	public:
		explicit RenderGraphRegistry(const RenderGraph& renderGraph)
			: _renderGraph{ renderGraph }
		{
		}

		RenderGraphRegistry(const RenderGraphRegistry&) = delete;
		RenderGraphRegistry& operator=(const RenderGraphRegistry&) = delete;

		[[nodiscard]] rhi::TextureHandle GetTexture(RGTextureHandle handle) const;
		[[nodiscard]] rhi::BufferHandle GetBuffer(RGBufferHandle handle) const;
		[[nodiscard]] const rhi::TextureDesc& GetTextureDesc(RGTextureHandle handle) const;

	private:
		const RenderGraph& _renderGraph;
	};
}
