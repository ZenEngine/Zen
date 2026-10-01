#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/SceneTextures.h> // GBufferOutput / kGBuffer*Format(単一定義=公開契約)
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;

	// テスト(RendererTests)がラスタ経路の G-Buffer 書き込みを読み戻すので公開する。
	[[nodiscard]] ZNRENDERER_API GBufferOutput AddGBufferPass(
		RenderGraph& graph, uint32_t width, uint32_t height, Span<const DrawPacket> packets);

	/**
	* 既存の G-Buffer ターゲットへ GBuffer リストを**追記**する(Load・クリアなし)。
	* VisBuffer 経路で「リゾルブ済み G-Buffer の上にレガシー(非メッシュレット)描画を合成」するために使う。
	* packets が空なら no-op。
	*/
	/**
	* 既存の G-Buffer ターゲットへレガシー(非メッシュレット)packet を描く(深度は Load・depth test Greater)。
	* clearTargets = MRT をクリアしてから描く(VisBuffer 経路でリゾルブより先に描くとき。背景/メッシュレット画素は
	* リゾルブが書く)/ false = 既存内容へ追記合成。
	*/
	void AddGBufferDrawPass(RenderGraph& graph, const GBufferOutput& targets, Span<const DrawPacket> packets,
		bool clearTargets = false);
}
