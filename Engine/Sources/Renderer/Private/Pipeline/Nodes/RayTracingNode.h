#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>

namespace zen
{
	/**
	* レイトレーシング維持(BeforeLighting+40): BLAS/TLAS 更新と適応プローブボリューム GI のベイク
	* (gi.bakevolume / gi.clearprobe)。
	*
	* どちらも **view ではなく scene の仕事**なので PrepareScene(エンジンフレーム 1 回)で駆動する。
	* 4 分割やプレビュー窓で同じシーンを複数 view が描いても TLAS 再構築とベイクは 1 回で、
	* 結果は scene が持つ(RenderScene::GetGiProbeVolume)。BuildGraph は成果の公開だけを行う。
	*
	* TLAS は読み手(RT 反射・パストレーサ・GI プローブのベイク / 動的更新・DebugView の RT 表示)がいるフレームだけ作る
	* (消費者ゲート。r.RayTracing.ConsumerGate。Docs/Design/RayTracing.md §1.1)。いなければ RayTracingScene::SkipFrame。
	*/
	class RayTracingNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"RayTracing")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit RayTracingNode(const RenderPipelineBuildContext& context);
		~RayTracingNode() override;

		void PrepareScene(RenderScenePrepareContext& ctx) override;
		void BuildGraph(RenderFrame& ctx) override;

	private:
		rhi::Device& _device;
	};
}
