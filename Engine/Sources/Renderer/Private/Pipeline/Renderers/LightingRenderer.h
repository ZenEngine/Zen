#pragma once

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h> // PipelineHandle
#include <memory>

namespace zen
{
	class SubsurfaceScatteringPass;
	class ClusteredLightCulling;

	/**
	* Deferred ライティング(BeforeLighting+50): Clustered カリング → フルスクリーン PS で G-Buffer/SSAO/SSR/
	* シャドウ/雲影/IBL/プローブ/プローブボリューム GI を累積し SceneColor(HDR)を確定する。
	* 成果 = FrameSceneColor::color / sceneDepth / sssDiffuse、Internal().clusterGrid。
	*/
	class LightingRenderer final
	{
	public:
		explicit LightingRenderer(const RenderPipelineBuildContext& context);
		~LightingRenderer();

		/**
		* クラスタのライトカリングと遅延ライティング → FrameSceneColor / ClusteredLightGrid。
		* ssao = AO term(無効 = AO 1)。reflections = 反射の層(RT 反射か従来 SSR。無効 = プローブ → スカイだけ)。
		* 戻り値 = 肌の拡散放射照度(r.SSS 有効時に分離して書く。無効 = SSS なし)。subsurface は分離の判定と定数に使う。
		*/
		[[nodiscard]] RGTextureHandle AddPasses(RenderFrame& ctx, SubsurfaceScatteringPass& subsurface, RGTextureHandle ssao,
			RGTextureHandle reflections);
		/** ライティング PSO(ReflectionProbe キャプチャのミニライティングが同じ PSO を使う)。 */
		[[nodiscard]] rhi::PipelineHandle LightingPipeline() const noexcept { return _lightingPipeline; }

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _lightingPipeline{};                       // フルスクリーン Deferred ライティング PSO
		std::unique_ptr<ClusteredLightCulling> _clusteredLightCulling; // Clustered Deferred のライトカリング(r.Lighting.Clustered)
	};
}
