#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <unordered_map>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class ShaderLibrary;

	/** TAA の設定(コード既定。CVar は r.TAA の on/off のみ)。 */
	struct TaaSettings final
	{
		float blendFactor{ 0.9f }; // 履歴の重み
		float clipGamma{ 1.0f };   // 分散クリップの γ(小さいほどゴーストに強く、ちらつきやすい)
	};

	/**
	* TAA resolve(TaaResolve.slang の CS)。HDR シーンカラー(雲合成後・トーンマップ前)へ履歴を蓄積し、
	* 蓄積結果(HistoryTexture の cur)を新しいシーンカラーとして返す。履歴は ViewId ごと
	* (VolumetricClouds と同型)。ジッタの注入と PerView(prevViewProj/jitter)の充填は
	* ViewportRenderer 側の責務で、本パスは消費するだけ。
	*/
	class TaaPass final
	{
	public:
		TaaPass(rhi::Device& device, ShaderLibrary& shaders);
		~TaaPass();

		TaaPass(const TaaPass&) = delete;
		TaaPass& operator=(const TaaPass&) = delete;

		[[nodiscard]] TaaSettings& Settings() noexcept { return _settings; }

		/** resolve を積み、蓄積後のシーンカラー(履歴 cur)を返す。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
			RGTextureHandle sceneDepth, RGTextureHandle velocity, RenderView& view);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		TaaSettings _settings{};
		std::unordered_map<uint64_t, HistoryTexture> _histories{}; // ViewId → 履歴(ping-pong)
	};
}
