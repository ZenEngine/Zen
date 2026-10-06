#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class HairSunShadowPass;
	class HairDensityPass;

	/**
	* 髪の太陽の層付きシャドウタイル(BeforeLighting+40 = LightInputs(30)の後・Lighting(50)の前。Docs/Design/StrandHair.md §6.3)。
	* シーンの HairFeature のインスタンスごとに、太陽の向きからの最前面の深度 + 4 層の不透明度を作り、HairShadowMapsProduct として
	* Lighting / Translucent / Effect / Hair が照明の共有関数(EvaluateDirectionalLight → HairSunShadow)で受ける。
	* グルームの GPU バッファはここで 1 回だけ import し、成果に載せて Hair ノードへ渡す(同じ物理バッファを 1 つのグラフへ 2 回 import しない)。
	* インスタンスが無い・太陽が無い・r.Hair.Shadow 0 なら何も積まない(成果は無効 = タイル数 0)。
	*/
	class HairShadowNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"HairShadow")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit HairShadowNode(const RenderPipelineBuildContext& context);
		~HairShadowNode() override;

		void BuildGraph(RenderFrame& ctx) override;

	private:
		rhi::Device& _device;
		std::unique_ptr<HairSunShadowPass> _pass;
		std::unique_ptr<HairDensityPass> _densityPass; // グルームごとに 1 回だけ(剛体 = ローカル空間で不変)
	};
}
