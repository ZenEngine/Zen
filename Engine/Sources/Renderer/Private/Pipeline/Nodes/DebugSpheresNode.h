#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <memory>

namespace zen
{

	/**
	* デバッグ球(AfterTransparents。HDR 段): GI プローブ球(r.GI.ShowProbes)/ ライティング参照球(r.DebugLightingSpheres)。
	*/
	class DebugSpheresNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"DebugSpheres")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit DebugSpheresNode(const RenderPipelineBuildContext& context);
		~DebugSpheresNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _debugLightingSpheresPipeline{}; // ライティング参照スフィア(r.DebugLightingSpheres)
		bool _showProbesSkipLogged{ false }; // r.GI.ShowProbes を描けない理由の 1 回だけログ
	};
}
