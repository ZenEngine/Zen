#pragma once
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;

	// G-Buffer の MRT フォーマット(単一定義)。PSO 側(MaterialShaderCache)と ReflectionProbe の
	// 面レンダも同じ値を使う(desc とターゲットの不一致を構造的に防ぐ)。
	inline constexpr rhi::TextureFormat kGBufferBaseColorFormat{ rhi::TextureFormat::B8G8R8A8_Unorm };
	inline constexpr rhi::TextureFormat kGBufferNormalFormat{ rhi::TextureFormat::R16G16_Float };     // octahedral 法線
	inline constexpr rhi::TextureFormat kGBufferRoughnessMetallicFormat{ rhi::TextureFormat::R8G8_Unorm };
	inline constexpr rhi::TextureFormat kGBufferDepthFormat{ rhi::TextureFormat::D32_Float };         // reverse-Z(クリア 0)

	/** G-Buffer パスの出力(MRT 3 枚 + 深度)。下流(SSAO/ライティング/ピッキング等)が SRV として読む。 */
	struct GBufferOutput final
	{
		RGTextureHandle baseColor{};
		RGTextureHandle normal{};
		RGTextureHandle rm{};
		RGTextureHandle depth{};
	};

	/**
	* G-Buffer パス: MRT 3 枚 + 深度(reverse-Z)を生成・クリアし、GBuffer draw list を実行する。
	* packet は graph フレームメモリ上の span(RenderPipeline がタグ別 collect からコピー済み)。
	* メッシュレット(GPU 駆動)経路の indirect 実行分岐はこのパスに閉じる(挿入点)。
	*/
	[[nodiscard]] GBufferOutput AddGBufferPass(
		RenderGraph& graph, uint32_t width, uint32_t height, Span<const DrawPacket> packets);

	/**
	* 既存の G-Buffer ターゲットへ GBuffer リストを**追記**する(Load・クリアなし)。
	* VisBuffer 経路で「リゾルブ済み G-Buffer の上にレガシー(非メッシュレット)描画を合成」するために使う。
	* packets が空なら no-op。
	*/
	void AddGBufferDrawPass(RenderGraph& graph, const GBufferOutput& targets, Span<const DrawPacket> packets);
}
