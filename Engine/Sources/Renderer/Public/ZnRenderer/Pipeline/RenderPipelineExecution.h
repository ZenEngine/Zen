#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/RenderPipelineProducts.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <cstdint>
#include <unordered_set>
#include <vector>

namespace zen
{
	/**
	* **1 回の Render の実行状態**(成果ストア・診断)。計画(RenderPipelinePlan)は不変・共有可能で、
	* 可変状態は全てここに置く = 同じ RenderPipeline で複数 view(左右眼 / 4 分割)を並列に構築できる。
	* 所有は view 単位(ViewportHistory::pipelineExecution)。RenderPipeline::Render が計画の配置へ bind し、
	* ノードごとに宣言を切り替えながら使う。
	*/
	class ZNRENDERER_API RenderPipelineExecution final
	{
	public:
		RenderPipelineExecution() = default;
		RenderPipelineExecution(const RenderPipelineExecution&) = delete;
		RenderPipelineExecution& operator=(const RenderPipelineExecution&) = delete;

		/** ノード間の成果(型付き・固定 slot)。 */
		RenderPipelineBlackboard products{};
		/** 「成果不足で飛ばした」警告の 1 回化(view ごと)。 */
		std::unordered_set<uint32_t> skipWarned{};
		/** 宣言違反の累計(この実行状態が生きている間)。 */
		uint32_t violations{ 0 };
		/** 最後に bind した配置(同じなら再 bind しない)。 */
		const RenderPipelineProductLayout* boundLayout{ nullptr };

		//--- 直近の Render の診断(renderpipeline.dump が読む。「なぜ走らなかったか」をコードを読まずに答えるため)。 ---
		/** 直近の Render で選ばれた分岐。 */
		RenderBranch lastBranch{ RenderBranch::Main };
		/** 直近の Render で成果不足により飛ばしたノード(instanceId の値)と、不足していた成果。 */
		struct SkippedNode final
		{
			uint32_t nodeId{ 0 };
			uint32_t productId{ 0 };
		};
		std::vector<SkippedNode> skippedLastRender{};
	};
}
