#pragma once

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <memory>

namespace zen
{

	/**
	* デバッグ球(半透明の後・TAA の前。HDR の sceneColor へ描く): GI プローブ球(viewport.giprobes)/ ライティング参照球(r.DebugLightingSpheres)。
	*/
	class DebugSpheresRenderer final
	{
	public:
		explicit DebugSpheresRenderer(const RenderPipelineBuildContext& context);
		~DebugSpheresRenderer();

		void AddPasses(RenderFrame& ctx);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _debugLightingSpheresPipeline{}; // ライティング参照スフィア(r.DebugLightingSpheres)
		bool _showProbesSkipLogged{ false }; // viewport.giprobes を描けない理由の 1 回だけログ
	};
}
