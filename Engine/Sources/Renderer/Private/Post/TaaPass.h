#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/** TAA の設定(コード既定。CVar は r.TAA の on/off のみ)。 */
	struct TaaSettings final
	{
		float blendFactor{ 0.9f }; // 履歴の重み
		float clipGamma{ 1.0f };   // 分散クリップの γ(小さいほどゴーストに強く、ちらつきやすい)
	};

	/**
	* TAA resolve(TaaResolve.slang の CS)。HDR シーンカラー(雲合成後・トーンマップ前)へ履歴を蓄積し、
	* 蓄積結果(HistoryTexture の cur)を新しいシーンカラーとして返す。履歴は単一
	* (VolumetricClouds と同型)。ジッタの注入と PerView(prevViewProj/jitter)の充填は
	* ViewportRenderer 側の責務で、本パスは消費するだけ。
	*/
	class ZNRENDERER_API TaaPass final
	{
	public:
		TaaPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~TaaPass();

		TaaPass(const TaaPass&) = delete;
		TaaPass& operator=(const TaaPass&) = delete;

		/**
		* resolve を積み、蓄積後のシーンカラー(履歴 cur)を返す。
		* viewHistory は view(ViewportId)対応の蓄積(ViewportHistory::taaHistory)— パスは stateless
		* (設定も呼び出しごとに受け取る)。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
			RGTextureHandle sceneDepth, RGTextureHandle velocity, RenderView& view, HistoryTexture& viewHistory,
			const TaaSettings& settings);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
