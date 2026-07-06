#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>

namespace zen
{
	class RenderGraph;
	class RenderSystem;
	class ViewportContext;

	/**
	* ViewportContext(視点 + 出力サイズ)とその RenderScene を 1 枚のオフスクリーン color へ描き、color を返す。
	* 「どう描くか」(ライティング PSO 等の技術)は `RenderSystem` から取り、context は「何をどこから描くか」
	* (scene/camera/size)だけを運ぶ。ここでローカル RenderView を組み(per-view CBV を device で upload=ViewSrg)、
	* feature から DrawPacket を集約 → packet を graph フレームメモリへコピー → パス群が Span を Execute。
	* context は非 const: fill 後に今フレームの視点行列を ViewHistory へ保存する(次フレームの prev 行列)。
	*/
	[[nodiscard]] ZNRENDERINTEGRATION_API RGTextureHandle RenderViewport(
		RenderGraph& graph, RenderSystem& system, ViewportContext& context);
}
