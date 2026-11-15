#pragma once

#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnRenderer/Upscale/TemporalUpscaler.h>
#include <ZnRenderer/Upscale/TemporalUpscalerInputs.h>
#include <ZnRhi/RhiFwd.h>
#include <cstdint>
#include <memory>

namespace zen
{
	class UpscalerVelocityPass;

	/**
	* XeSS 超解像(RenderPipeline の外部テンポラルアップスケーラ。ポストプロセスの後・露出の前・Main 分岐)。
	*  - 入力: ポスト後の HDR sceneColor(内部解像度)+ sceneDepth(reverse-Z)+ velocity(エンジン規約)。
	*    velocity は UpscalerVelocityPass で密なピクセル単位 MV(現在 → 前フレーム)へ変換して渡す(低解像度 MV 規約)。
	*  - 出力: 出力解像度の HDR(RGBA16F)を返す(sceneColor は触らない)= Upscale 段はリサンプルせずそのまま使う。
	*  - ジッタ系列: Halton(2,3) を比に応じた位相数で回し、品質段階から内部解像度比を返す
	*    (r.XeSS.Quality < 0 なら r.RenderScale に従う)。
	*  - 走る条件: r.XeSS != 0 かつパストレーサが置き換えていないこと・velocity があること。それ以外は無効ハンドルを返す
	*    (= Upscale 段のバイリニアへ)。
	*  - SDK コンテキストはこの実体が所有する(パイプライン = viewport 専属)。出力解像度/品質が変わると Init し直す。
	*    破棄前に device.WaitIdle()(コンテキストの GPU 資源が in-flight のまま消えないように)。
	* 規約の写像: ジッタは NDC(view.Jitter*)→ 内部解像度ピクセルへ(ndc = 2 * px / size)、XeSS の
	* jitterOffsetY は射影行列 [2][1] から**減算**する規約なので y を反転して渡す。深度は INVERTED_DEPTH、
	* 露出は SDK の自動露出(HDR の非プリエクスポーズ入力)。
	*/
	class XessTemporalUpscaler final : public ITemporalUpscaler
	{
	public:
		static constexpr const char8_t* kName{ u8"XeSS.Upscaler" };

		explicit XessTemporalUpscaler(const RenderPipelineBuildContext& context);
		~XessTemporalUpscaler() override;

		[[nodiscard]] const char8_t* Name() const noexcept override { return kName; }
		[[nodiscard]] TemporalViewSetup ResolveTemporalSetup(const TemporalViewSetupRequest& request) const noexcept override;
		[[nodiscard]] RGTextureHandle AddPasses(RenderFrame& frame) override;

		/** 診断: 直近の AddPasses で xessD3D12Execute を積んだか。 */
		[[nodiscard]] bool ExecutedLastBuild() const noexcept { return _executedLastBuild; }
		/** 診断: 直近の AddPasses で SDK の履歴をリセットしたか(初回 / view 切替 / リサイズ / フレーム飛び / 履歴世代の変化)。 */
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
		// SDK 固有の状態(コンテキスト内の履歴/重み)はこの実体が所有し、無効化の通知(view の TemporalEpoch)にだけ従う。
		TemporalUpscalerHistory _history{}; // 履歴のリセット判定(エンジンの履歴と同じ条件。共通の入口)
		bool _resetLastBuild{ false };
	};
}
