#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRenderer/Pipeline/RenderPipelineCapabilities.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class TaaPass;
	class TemporalAntiAliasingPass;

	/**
	* TAA resolve(BeforePostProcess の先頭): 雲/半透明合成後の HDR へ履歴を蓄積し SceneColor を差し替える。
	* r.AA=1 のときだけ走る(Off/FXAA/External は素通し)。パストレーサ有効時もスキップ(蓄積が AA を担う)。
	* **ジッタ系列の provider**(ITemporalJitterProvider: Halton(2,3) 8 位相・内部解像度比は r.RenderScale のまま)。
	* 外部アップスケーラ(XeSS 等)は Recipe でこのノードを外し、自分が同じ能力を提供する = 差し替え単位。
	* velocity は VelocityNode(水パスの前)が作る。未作成(経路差)ならここで作る。
	*/
	class TaaNode final : public IRenderPipelineNode, public ITemporalJitterProvider
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Taa")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit TaaNode(const RenderPipelineBuildContext& context);
		~TaaNode() override;

		[[nodiscard]] void* QueryCapability(StringId capability) noexcept override;
		void BuildGraph(RenderFrame& ctx) override;

		//--- ITemporalJitterProvider ---
		[[nodiscard]] Result ResolveTemporalSetup(const Request& request) const noexcept override;

	private:
		rhi::Device& _device;
		std::unique_ptr<TaaPass> _taaPass; // 従来の TAA resolve(r.TAA.Method 0。履歴は ViewportHistory::taaHistory)
		std::unique_ptr<TemporalAntiAliasingPass> _temporalAntiAliasingPass; // 既定の TAA(r.TAA.Method 1)
	};
}
