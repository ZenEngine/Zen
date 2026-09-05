#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class PathTracerPass;

	/**
	* リファレンス・パストレーサ(AfterLighting+10): r.PathTracer 有効かつ RT シーン Ready なら SceneColor を
	* PT 結果へ差し替える(frame.pathTracerActive。以降の雲影/半透明/velocity はスキップされる)。
	*/
	class PathTracerNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"PathTracer")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit PathTracerNode(const RenderPipelineBuildContext& context);
		~PathTracerNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;
		/** PT がこの view で有効になり得るか(TAA のジッタ注入判定に使う。frame 非依存の静的判定)。 */
		[[nodiscard]] bool WouldOverride() const;

	private:
		rhi::Device& _device;
		std::unique_ptr<PathTracerPass> _pathTracerPass; // リファレンス・パストレーサ(r.PathTracer。DXR 必須)
		bool _applyGlobalPathTracer{ true };           // r.PathTracer(グローバル)をこの viewport にも適用するか(desc 由来)
	};
}
