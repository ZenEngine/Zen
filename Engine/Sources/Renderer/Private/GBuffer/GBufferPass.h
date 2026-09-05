#pragma once
#include <ZnRenderer/Pipeline/SceneTextures.h> // GBufferOutput / kGBuffer*Format(単一定義=公開契約)
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;

	[[nodiscard]] GBufferOutput AddGBufferPass(
		RenderGraph& graph, uint32_t width, uint32_t height, Span<const DrawPacket> packets);

	/**
	* 既存の G-Buffer ターゲットへ GBuffer リストを**追記**する(Load・クリアなし)。
	* VisBuffer 経路で「リゾルブ済み G-Buffer の上にレガシー(非メッシュレット)描画を合成」するために使う。
	* packets が空なら no-op。
	*/
	void AddGBufferDrawPass(RenderGraph& graph, const GBufferOutput& targets, Span<const DrawPacket> packets);
}
