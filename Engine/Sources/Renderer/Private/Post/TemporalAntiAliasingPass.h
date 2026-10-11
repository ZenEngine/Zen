#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;
	class HistoryTexture;

	/** 既定の TAA の設定(Docs/Design/TemporalAntiAliasing.md §7)。 */
	struct TemporalAntiAliasingSettings final
	{
		float sharpness{ 0.25f }; // RCAS の強さ 0..1。0 = シャープンのパスを積まない
	};

	/** 既定の TAA の入力(すべて内部解像度)。 */
	struct TemporalAntiAliasingInputs final
	{
		RGTextureHandle sceneColor{};   // HDR(雲合成後・トーンマップ前)
		RGTextureHandle sceneDepth{};   // reverse-Z
		RGTextureHandle velocity{};     // エンジンの velocity(RG16F・UV・prevUv = uv − velocity・静止画素は 0)
		RGTextureHandle reactiveMask{}; // 任意(R8・1 = 履歴を使わない)。無効 = 無し
	};

	/**
	* 既定の TAA(Passes/TemporalAntiAliasing.slang)。Clear → Prepare → Resolve(→ Sharpen)を積み、新しいシーンカラーを返す。
	* 履歴は 2 本(色 RGBA16F・蓄積 R8)を同じ key で import し、**両方が有効なときだけ**前フレームを読む(片方だけの継続を許さない)。
	* パスは stateless(履歴は view の状態 = ViewportHistory が持つ)。
	*/
	class ZNRENDERER_API TemporalAntiAliasingPass final
	{
	public:
		TemporalAntiAliasingPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~TemporalAntiAliasingPass();

		TemporalAntiAliasingPass(const TemporalAntiAliasingPass&) = delete;
		TemporalAntiAliasingPass& operator=(const TemporalAntiAliasingPass&) = delete;

		[[nodiscard]] RGTextureHandle AddPasses(RenderGraph& graph, const TemporalAntiAliasingInputs& inputs, RenderView& view,
			HistoryTexture& colorHistory, HistoryTexture& accumulationHistory, const TemporalAntiAliasingSettings& settings);

		/**
		* 投影行列(列優先 m[col*4 + row])の z・w 行 (A, B, C, D)。シェーダは「カメラからの前向きの距離」= |(B − d·D) / (d·C − A)| を使う
		* (透視・正射影の両方で正しい。ジッタは x・y にしか入らないのでジッタ入りの行列でも同じ)。
		*/
		[[nodiscard]] static Vector4f DepthToLinearCoefficients(const Matrix44f& viewToClip) noexcept;

		/** RCAS の定数: sharpness 0..1 → exp2(−(2 − 2·sharpness))。 */
		[[nodiscard]] static float RcasSharpness(float sharpness) noexcept;

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _clearPipeline{};
		rhi::PipelineHandle _preparePipeline{};
		rhi::PipelineHandle _resolvePipeline{};
		rhi::PipelineHandle _sharpenPipeline{};
	};
}
