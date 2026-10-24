#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <memory>

namespace zen
{
	class HairProjectPass;
	class HairLightingPass;
	class HairRasterPass;
	class HairCompositePass;
	class HairThickPass;

	/**
	* ストランドの髪(BeforeTransparents・Velocity の後・Water の前。Docs/Design/StrandHair.md §4.1 の段 H・I)。
	* シーンの HairFeature のインスタンスごとに 投影 → 頂点ごとの照明 → ラスタ(タイル単位の書き込み型 + 8 層)を積み、
	* 結果を SceneColor(rgb + 透過率のブレンド)と SceneDepth(累積被覆がしきい値を超えた画素)へ合成する。
	* 速度バッファがあるフレームは、髪の深度を書いた画素の速度も書く(インスタンスの剛体の動き + カメラの動き)。
	* r.Hair.ThickWidth > 0 のとき、画面上の幅がそれ以上の毛は不透明の四角形で先に描く(HairThickPass)。
	* 背景(空・フォグ込みの不透明)が出来上がってから上に合成し、水・半透明は髪の深度でテストされる。
	* インスタンスが無ければ何も積まない。パストレーサが有効なビューでも積まない。
	* 未: カリングと LOD(段 E)・髪どうしの影(段 G)・毛ごとの速度(シミュレーションが入ってから)・
	* インスタンスをまたいだ層の並べ替え(インスタンスごとに順に合成する)。
	*/
	class HairNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Hair")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit HairNode(const RenderPipelineBuildContext& context);
		~HairNode() override;

		void BuildGraph(RenderFrame& ctx) override;

	private:
		rhi::Device& _device;
		std::unique_ptr<HairProjectPass> _projectPass;
		std::unique_ptr<HairLightingPass> _lightingPass;
		std::unique_ptr<HairRasterPass> _rasterPass;
		std::unique_ptr<HairCompositePass> _compositePass;
		std::unique_ptr<HairThickPass> _thickPass;
	};
}
