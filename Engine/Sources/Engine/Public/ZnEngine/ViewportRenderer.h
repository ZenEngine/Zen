#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>

namespace zen
{
	class RenderGraph;
	class ViewportContext;

	/**
	* ViewportContext(視点 + 出力サイズ)とその RenderScene を 1 枚のオフスクリーン color へ描き、color を返す。
	* RenderView はここ(サイズ確定後)で `BuildRenderView(camera, size)` 生成する。Ui コンポジタが backbuffer へ合成する。
	*/
	[[nodiscard]] ZNENGINE_API RGTextureHandle RenderViewport(RenderGraph& graph, const ViewportContext& context);
}
