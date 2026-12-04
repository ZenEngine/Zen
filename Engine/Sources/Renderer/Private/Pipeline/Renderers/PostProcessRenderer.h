#pragma once

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class VelocityPass;
	class BloomPass;
	class DepthOfFieldPass;
	class MotionBlurPass;
	class SeparateTranslucencyCompositePass;

	/**
	* HDR ポストプロセス(BeforePostProcess、Taa 段の後):(SSR 色履歴 capture)→ DOF → モーションブラー →
	* (分離半透明の合成)→ Bloom のピラミッド。結果 = FrameSceneColor::color の差し替え(トーンマップ前の最終 HDR。Bloom は含まない)と、
	* Bloom の合成の入力(FrameBloom。合成はトーンマップのパスが行う)。TAA は直前の AddTaa = 外部アップスケーラの差し替え単位。
	*/
	class PostProcessRenderer final
	{
	public:
		explicit PostProcessRenderer(const RenderPipelineBuildContext& context);
		~PostProcessRenderer();

		/**
		* FrameSceneColor::color へ DOF → モーションブラー → 分離半透明の合成を掛ける(velocity が無ければ velocityPass で作る)。
		* separateTranslucency = DOF / MB の後に重ねる半透明の層(無効 = 無し)。
		* 戻り値 = Bloom の合成の入力(無効 = Bloom なし)。シーンカラーへは混ぜない = 露出の測光は Bloom 無しの HDR を読む
		* (Bloom 後を測るとフィードバックで揺れる)。
		*/
		[[nodiscard]] FrameBloom AddPasses(RenderFrame& ctx, VelocityPass& velocityPass,
			RGTextureHandle separateTranslucency);

	private:
		rhi::Device& _device;
		std::unique_ptr<BloomPass> _bloomPass;               // Bloom のピラミッド(r.Bloom。TAA 後の HDR から)
		std::unique_ptr<DepthOfFieldPass> _depthOfFieldPass; // DOF(r.DOF。TAA 後・Bloom 前)
		std::unique_ptr<MotionBlurPass> _motionBlurPass;     // モーションブラー(r.MotionBlur。DOF 後)
		std::unique_ptr<SeparateTranslucencyCompositePass> _separateTranslucencyComposite; // 分離半透明の合成(DOF / MB の後・Bloom 前)
	};
}
