#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRenderer/Pipeline/RenderPipelineCapabilities.h>
#include <ZnRhi/RhiFwd.h>
#include <cstdint>
#include <memory>

namespace zen
{
	class UpscalerVelocityPass;

	/**
	* XeSS 超解像ノード(AfterPostProcess・Main 分岐・Output の直前)。
	*  - 入力: ポスト後の HDR SceneColor(内部解像度)+ SceneDepth(reverse-Z)+ Velocity(エンジン規約)。
	*    Velocity は UpscalerVelocityPass で密なピクセル単位 MV(現在 → 前フレーム)へ変換して渡す(低解像度 MV 規約)。
	*  - 出力: 出力解像度の HDR(RGBA16F)。SceneColor を差し替え UpscaledColor を Produces する = Output は
	*    リサンプルせずそのまま使う。
	*  - ジッタ系列の provider(ITemporalJitterProvider): Halton(2,3) を比に応じた位相数で回し、品質段階から
	*    内部解像度比を返す(r.XeSS.Quality < 0 なら r.RenderScale に従う)。
	*  - 走る条件: r.XeSS != 0 かつパストレーサが置き換えていないこと。それ以外はスキップ(= Output のバイリニアへ)。
	*  - SDK コンテキストはノード所有(パイプライン = viewport 専属)。出力解像度/品質が変わると Init し直す。
	*    破棄前に device.WaitIdle()(コンテキストの GPU 資源が in-flight のまま消えないように)。
	* 規約の写像: ジッタは NDC(view.Jitter*)→ 内部解像度ピクセルへ(ndc = 2 * px / size)、XeSS の
	* jitterOffsetY は射影行列 [2][1] から**減算**する規約なので y を反転して渡す。深度は INVERTED_DEPTH、
	* 露出は SDK の自動露出(HDR の非プリエクスポーズ入力)。
	*/
	class XessUpscalerNode final : public IRenderPipelineNode, public ITemporalJitterProvider
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"XeSS.Upscaler")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit XessUpscalerNode(const RenderPipelineBuildContext& context);
		~XessUpscalerNode() override;

		[[nodiscard]] void* QueryCapability(StringId capability) noexcept override;
		void BuildGraph(RenderFrame& ctx) override;

		//--- ITemporalJitterProvider ---
		[[nodiscard]] Result ResolveTemporalSetup(const Request& request) const noexcept override;

		/** 診断: 直近の BuildGraph で xessD3D12Execute を積んだか。 */
		[[nodiscard]] bool ExecutedLastBuild() const noexcept { return _executedLastBuild; }
		/** 診断: 直近の BuildGraph で SDK の履歴をリセットしたか(初回 / view 切替 / リサイズ / フレーム飛び / 履歴世代の変化)。 */
		[[nodiscard]] bool ResetHistoryLastBuild() const noexcept { return _resetLastBuild; }

	private:
		struct Context; // SDK ハンドルと初期化状態(Private 実装。SDK ヘッダを公開ヘッダへ漏らさない)

		/** 出力解像度/品質に合ったコンテキストを用意する。false = SDK 無し/失敗(1 回だけログ)。 */
		[[nodiscard]] bool EnsureContext(uint32_t outputWidth, uint32_t outputHeight, int32_t quality);
		void DestroyContext() noexcept;

		rhi::Device& _device;
		std::unique_ptr<UpscalerVelocityPass> _velocityPass;
		std::unique_ptr<Context> _context;
		bool _failed{ false };            // SDK 初期化に失敗した(以後スキップ。ログ済み)
		bool _executedLastBuild{ false };
		// 履歴リセット判定(初回/リサイズ/view 切替/フレーム飛び/履歴世代 = ViewportContext::InvalidateTemporalHistory)。
		// SDK 固有の状態(コンテキスト内の履歴/重み)はこのノードが所有し、無効化の通知(view の TemporalEpoch)にだけ従う。
		uint64_t _lastViewId{ 0 };
		uint64_t _lastFrameIndex{ ~0ull };
		uint32_t _lastInputWidth{ 0 };
		uint32_t _lastInputHeight{ 0 };
		uint32_t _lastEpoch{ 0 };
		bool _resetLastBuild{ false };
	};
}
