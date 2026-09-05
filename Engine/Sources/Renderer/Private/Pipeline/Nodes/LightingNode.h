#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h> // PipelineHandle
#include <memory>

namespace zen
{
	class ClusteredLightCulling;

	/**
	* Deferred ライティング(BeforeLighting+50): Clustered カリング → フルスクリーン PS で G-Buffer/SSAO/SSR/
	* シャドウ/雲影/IBL/プローブ/プローブボリューム GI を累積し SceneColor(HDR)を確定する。
	* 成果 = frame.sceneColor / sceneDepth / sssDiffuse、Internal().clusterGrid。
	*/
	class LightingNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Lighting")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit LightingNode(const RenderPipelineBuildContext& context);
		~LightingNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;
		/** ライティング PSO(ReflectionProbe キャプチャのミニライティングが同じ PSO を使う)。 */
		[[nodiscard]] rhi::PipelineHandle LightingPipeline() const noexcept { return _lightingPipeline; }

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _lightingPipeline{};                       // フルスクリーン Deferred ライティング PSO
		std::unique_ptr<ClusteredLightCulling> _clusteredLightCulling; // Clustered Deferred のライトカリング(r.Lighting.Clustered)
	};
}
