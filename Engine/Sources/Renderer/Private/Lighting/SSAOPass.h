#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/** XeGTAO の画質/チューニング設定(XeGTAO.h の GTAOSettings 相当。既定値もオリジナルと同じ)。 */
	struct SsaoSettings final
	{
		int qualityLevel{ 2 };  // 0: Low / 1: Medium / 2: High / 3: Ultra
		int denoisePasses{ 1 }; // 0: 無効 / 1: Sharp / 2: Medium / 3: Soft
		float radius{ 0.5f };   // ワールド(view)空間の遮蔽半径

		// auto-tune 済みヒューリスティック(通常は変更不要)
		float radiusMultiplier{ 1.457f };
		float falloffRange{ 0.615f };
		float sampleDistributionPower{ 2.0f };
		float thinOccluderCompensation{ 0.0f };
		float finalValuePower{ 2.2f };
		float depthMipSamplingOffset{ 3.30f };

		/** XeGTAO の空間ノイズ位相。TAA 有効時に RenderPipeline が frameIndex%64 を入れる(蓄積で平滑化)。 */
		uint32_t temporalNoiseIndex{ 0 };
	};

	/**
	* XeGTAO(https://github.com/GameTechDev/XeGTAO 1.30)ベースの SSAO パス。
	* シェーダは Shaders/Private/XeGtao.slang(コア移植)+ Ssao.slang(エントリ群)。
	*
	* <see cref="AddPasses"/> が CS 3 種のパス群を graph へ積む:
	*   1. 深度プリフィルタ: NDC 深度 → view 空間深度の MIP チェーン(R16F ×5 段、per-mip UAV)
	*   2. メイン GTAO: 作業 AO term(R8_Uint)+ 深度エッジ(R8_Unorm)を出力
	*   3. デノイズ: エッジ考慮の空間フィルタを denoisePasses 回(最低 1 回)ピンポン実行
	*
	* 入力は G-Buffer 深度(D32, reverse-Z)と法線(RG16F oct・ワールド空間)。
	* 出力は R8_Uint の AO term(可視率 × 255。255 = 遮蔽なし)。ライティング側は /255 して環境光へ乗算する。
	*/
	class SSAOPass final
	{
	public:
		SSAOPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~SSAOPass();

		SSAOPass(const SSAOPass&) = delete;
		SSAOPass& operator=(const SSAOPass&) = delete;

		[[nodiscard]] SsaoSettings& Settings() noexcept { return _settings; }
		[[nodiscard]] const SsaoSettings& Settings() const noexcept { return _settings; }

		/**
		* SSAO のパス群を graph へ積み、最終 AO term(R8_Uint)のハンドルを返す。
		* `view` は寸法と view/projection 行列が設定済みであること。
		*/
		[[nodiscard]] RGTextureHandle AddPasses(RenderGraph& graph, const RenderView& view,
			RGTextureHandle sceneDepth, RGTextureHandle gbufferNormal);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _prefilterPipeline{};
		rhi::PipelineHandle _mainPipelines[4]{}; // インデックス = qualityLevel
		rhi::PipelineHandle _denoisePipeline{};
		rhi::PipelineHandle _denoiseLastPipeline{};
		SsaoSettings _settings{};
	};
}
