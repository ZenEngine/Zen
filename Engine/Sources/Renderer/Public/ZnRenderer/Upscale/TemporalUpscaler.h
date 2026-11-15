#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <cstdint>
#include <memory>

namespace zen
{
	struct RenderFrame;
	struct RenderPipelineBuildContext;

	/** view を組む前に解く「このフレームのジッタと内部解像度比」の問い合わせ。 */
	struct TemporalViewSetupRequest final
	{
		uint64_t frameIndex{ 0 };      // viewport ローカルのフレーム番号(系列の位相)
		uint32_t outputWidth{ 0 };     // 出力(viewport)解像度
		uint32_t outputHeight{ 0 };
		float requestedRenderScale{ 1.0f }; // r.RenderScale(希望を持たないときの内部解像度比)
	};

	/**
	* ジッタ規約: `pixelX/pixelY` は**内部解像度のピクセル単位**([-0.5, 0.5])で、NDC への写像は
	* `ndc += 2 * pixel / renderSize`(x/y とも同符号。PerView.jitter と同じ向き)。SDK 固有の符号(XeSS は y 反転)は
	* アップスケーラ側で吸収する。
	*/
	struct TemporalViewSetup final
	{
		bool active{ false };          // true = このフレームはジッタを注入し velocity を集める(テンポラル蓄積が動く)
		float renderScale{ 1.0f };     // 内部解像度比(0.25..1)。希望を持たなければ request の値をそのまま返す
		float pixelX{ 0.0f };          // 内部解像度ピクセル単位のジッタ(active=false なら 0)
		float pixelY{ 0.0f };
	};

	/**
	* **外部のテンポラルアップスケーラ**(XeSS / FSR / DLSS 等のプラグイン)。パイプラインの唯一の差し込み口。
	* 実体があるパイプラインでは標準 TAA の代わりにこれが走る(RenderPipeline::Render。位置 = ポストプロセスの後・露出の前):
	*  - 入力: frame.blackboard の FrameSceneColor(color / depth = 内部解像度、pathTraced)と FrameVelocity(エンジン規約)。
	*    SDK へ渡す束は MakeTemporalUpscalerInputs(TemporalUpscalerInputs.h)で作る。
	*  - 出力: 出力解像度の HDR 色を返す(FrameSceneColor は触らない)。無効ハンドル = 今回は作らなかった
	*    (Off・初期化失敗・velocity なし 等)= Upscale 段がバイリニアで揃える。
	*  - ジッタ系列と内部解像度比もここが決める(結線層が view を組む前に RenderPipeline::ResolveTemporalViewSetup 経由で引く)。
	* SDK のコンテキスト等の GPU 資源は実体が所有する(パイプライン = viewport 専属)。
	*/
	class ITemporalUpscaler
	{
	public:
		virtual ~ITemporalUpscaler() = default;

		/** 識別名(診断・プラグイン側が自分の実体かを確かめる用)。文字列リテラルを返す。 */
		[[nodiscard]] virtual const char8_t* Name() const noexcept = 0;
		[[nodiscard]] virtual TemporalViewSetup ResolveTemporalSetup(const TemporalViewSetupRequest& request) const noexcept = 0;
		[[nodiscard]] virtual RGTextureHandle AddPasses(RenderFrame& frame) = 0;
	};

	/**
	* アップスケーラの生成関数(パイプラインごとに 1 回。null を返してよい = このパイプラインには積まない = 標準 TAA が走る。
	* プラグインは自分の有効化 CVar を見て返す)。
	*/
	using TemporalUpscalerFactory = std::unique_ptr<ITemporalUpscaler> (*)(const RenderPipelineBuildContext& context);

	/**
	* 生成関数を登録する(プラグインの Startup)。登録できるのはプロセスに 1 つ(false = 既に別の生成関数がある。ログ済み)。
	* 登録 / 解除 / NotifyTemporalUpscalerChanged は世代を進める = 既存のパイプラインは次に取得されたとき
	* (RenderSystem::GetOrCreateViewportPipeline)か RenderSystem::RefreshTemporalUpscalers で実体を作り直す。
	* プラグインを unload する前に、解除してから RefreshTemporalUpscalers を呼ぶこと(古い DLL のコードを指す実体を残さない)。
	*/
	ZNRENDERER_API bool RegisterTemporalUpscaler(TemporalUpscalerFactory factory);
	/** 登録を外す(factory が今の登録と違えば何もしない)。 */
	ZNRENDERER_API void UnregisterTemporalUpscaler(TemporalUpscalerFactory factory);
	/** 生成関数の判断材料(有効化 CVar 等)が変わった = 既存パイプラインの実体を作り直すべき。 */
	ZNRENDERER_API void NotifyTemporalUpscalerChanged() noexcept;
	[[nodiscard]] ZNRENDERER_API uint64_t TemporalUpscalerGeneration() noexcept;
	/** 今の登録で実体を作る(未登録 / 生成関数が積まないと判断 = null)。RenderPipeline が呼ぶ。 */
	[[nodiscard]] ZNRENDERER_API std::unique_ptr<ITemporalUpscaler> CreateTemporalUpscaler(const RenderPipelineBuildContext& context);
}
