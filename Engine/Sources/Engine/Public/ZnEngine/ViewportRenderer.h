#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>

namespace zen
{
	class RenderGraph;
	class ViewportContext;

	/**
	* ViewportContext(視点 + 出力サイズ)とその RenderScene を 1 枚のオフスクリーン color へ描き、color を返す。
	* ここでローカル RenderView を組み(per-view CBV を device で upload=ViewSrg)、feature から DrawPacket を集約 →
	* packet を graph フレームメモリへコピー → forward パス 1 つが Span を Execute(外部寿命に依存しない)。
	*/
	[[nodiscard]] ZNENGINE_API RGTextureHandle RenderViewport(
		RenderGraph& graph, rhi::Device& device, const ViewportContext& context);
}
