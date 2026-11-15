#pragma once
#include "../Common/HzbPass.h"
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/** SSR の入力(G-Buffer 一式 + 任意の velocity)。 */
	struct SsrInputs final
	{
		RGTextureHandle depth{};
		RGTextureHandle normal{};
		RGTextureHandle roughnessMetallic{};
		/**
		* Velocity(RG16F・UV 差 cur−prev。無効 = カメラ再投影のみ)。有効なら、反射面の履歴の再投影と交点の
		* 前フレーム色の取得で、非ゼロの画素は velocity を使い、ゼロ(静止物・空)は prevViewProj のカメラ再投影へ倒す(TAA と同じ使い分け)。
		*/
		RGTextureHandle velocity{};
	};

	/**
	* SSR の denoiser(r.SSR.Denoiser 1。SsrDenoise.slang。RenderPipeline.md §2-1-m)が使う履歴。view 状態(ViewState)が所有する。
	* null(いずれか)なら従来の resolve + temporal。
	*/
	struct SsrDenoiserHistories final
	{
		HistoryTexture* moments{ nullptr }; // {分散, 標本数}(RG16F)
		HistoryTexture* surface{ nullptr }; // {法線 xyz, 粗さ}(RGBA16F)
		HistoryTexture* depth{ nullptr };   // 深度(R32F)
		[[nodiscard]] bool Complete() const noexcept { return moments != nullptr && surface != nullptr && depth != nullptr; }
	};

	/**
	* Stochastic Screen-Space Reflections。構成と出典は Ssr.slang 冒頭を参照
	* (VNDF レイ + Hi-Z 走査 + 近傍レイ再利用 + テンポラル蓄積)。
	*
	* 出力(rgb=放射輝度, a=信頼度)はライティングが**反射の最上層**として合成する
	* (信頼度 lerp。外れたらローカルプローブ → スカイへフォールバック)。
	*
	* 色ソースは**前フレームの最終 HDR**(1 フレーム遅れの標準トリック): フレーム末に
	* <see cref="AddSceneColorCapture"/> がシーンカラーを履歴へコピーし、翌フレームの resolve が
	* 交点の再投影位置で引く。AddPasses が有効な出力を返したフレームは**必ず** capture も呼ぶこと
	* (履歴 cur の書き込み契約)。
	*/
	class ZNRENDERER_API SsrPass final
	{
	public:
		SsrPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~SsrPass();

		SsrPass(const SsrPass&) = delete;
		SsrPass& operator=(const SsrPass&) = delete;

		/** AddPasses の結果(同じグラフの中でだけ有効)。 */
		struct FrameOutput final
		{
			RGTextureHandle term{};               // SSR term(RGBA16F)。無効 = 前フレーム色が未確定(初回 / リサイズ)= 今フレームは SSR なし
			HistoryTextureHandles colorHistory{}; // 今グラフへ import した色履歴。同じフレームの AddSceneColorCapture へそのまま渡す
			RGBufferHandle rayArgs{};             // レイの一覧の引数({レイ数, グループ数 X, Y, 1}・raw 16B・CopySrc 可)。検証用
		};

		/**
		* SSR 一式(Hi-Z 生成 → trace → resolve → temporal)を積む。term が無効なら呼び出し側はライティングへ渡さない。
		* **呼んだら同じフレームで AddSceneColorCapture を必ず呼ぶこと**(term が無効でも。色履歴の cur を書く契約)。
		*/
		[[nodiscard]] FrameOutput AddPasses(RenderGraph& graph, const RenderView& view,
			const SsrInputs& inputs, uint32_t width, uint32_t height,
			HistoryTexture& colorHistory, HistoryTexture& ssrHistory, const SsrDenoiserHistories& denoiser = {});

		/**
		* r.SSR.Denoiser 1 の 1 フレーム分の資源: import 済みの履歴 4 つ(同じ key。初回・リサイズは 4 つとも無効)と、分類が作る
		* denoiser のタイル(8×8)の旗 / 一覧 / DispatchIndirect の引数。AddPasses が分類の前に用意する(分類が前フレームの分散を読む)。
		*/
		struct DenoiserFrame final
		{
			HistoryTextureHandles term{};    // SSR term(rgb, 信頼度)
			HistoryTextureHandles moments{}; // {分散, 標本数}
			HistoryTextureHandles surface{}; // {法線, 粗さ}
			HistoryTextureHandles depth{};   // 深度
			bool historyValid{ false };
			RGTextureHandle tileFlags{};     // R8_Uint(ceil(w/8) × ceil(h/8))
			RGBufferHandle tileList{};       // uint × タイル数
			RGBufferHandle tileArgs{};       // { タイル数, 1, 1, 0 }
		};

		/**
		* r.SSR.Denoiser 1: ヒットレコードから FidelityFX 型の denoiser(再投影 → 空間フィルタ → テンポラル。SsrDenoise.slang)を積み、
		* ライティングが読む term(= frame.term.cur)を返す。AddResolveAndTemporal の代わり。再投影と空間フィルタはタイル一覧の分だけ回る。
		*/
		[[nodiscard]] RGTextureHandle AddDenoiser(RenderGraph& graph, const RenderView& view,
			const SsrInputs& inputs, RGTextureHandle intersect, RGTextureHandle hitWorld,
			uint32_t width, uint32_t height, const DenoiserFrame& frame, float maxRoughness);

		/**
		* ヒットレコード 2 枚(intersect = RGBA16F {交点の色, 信頼度} / hitWorld = RGBA32F {交点の world, pdf。0 = 色なし})から
		* resolve(近傍の D_local / pdf_neighbor の比推定)→ テンポラル蓄積を積み、ライティングが読む term(= history の cur)を返す。
		* SSR の AddPasses の後段と同じもの。RT 反射(ReflectionsPass)も同じ形のレコードを書いてここへ流す
		* (Docs/Design/RayTracedReflectionsImplementationPlan.md D3)。maxRoughness = 粗さのフェードの上限(各画素の粗さで掛ける)。
		*/
		[[nodiscard]] RGTextureHandle AddResolveAndTemporal(RenderGraph& graph, const RenderView& view,
			const SsrInputs& inputs, RGTextureHandle intersect, RGTextureHandle hitWorld,
			uint32_t width, uint32_t height, HistoryTexture& history, float maxRoughness);

		/** フレーム末: 最終 HDR シーンカラーを色履歴へコピーする(翌フレームの SSR 色ソース)。
		* colorHistory は同一フレームの AddPasses が返した FrameOutput::colorHistory を渡すこと。 */
		void AddSceneColorCapture(RenderGraph& graph, RGTextureHandle sceneColor,
			uint32_t width, uint32_t height, const HistoryTextureHandles& colorHistory) const;

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _clearRaysPipeline{};
		rhi::PipelineHandle _classifyPipeline{};
		rhi::PipelineHandle _buildRayArgsPipeline{};
		rhi::PipelineHandle _tracePipeline{};
		rhi::PipelineHandle _resolvePipeline{};
		rhi::PipelineHandle _temporalPipeline{};
		rhi::PipelineHandle _copyColorPipeline{};
		rhi::PipelineHandle _denoiseReprojectPipeline{};       // SsrDenoise.slang(r.SSR.Denoiser 1)
		rhi::PipelineHandle _denoisePrefilterPipeline{};
		rhi::PipelineHandle _denoiseResolveTemporalPipeline{};

		HzbPass _hzb; // SSR 専用の Hi-Z 生成(SPD atomic は同一グラフ内で共有不可 = 専用実体)

		// 履歴(色/蓄積)は view 状態(ViewState)が所有し、AddPasses が参照で受け取る。
		// 今グラフの import 結果は AddPasses の戻り値(FrameOutput)で呼び手へ返す(メンバで運ばない)。

		// レイ生成のブルーノイズ(SsrBlueNoiseTable。128×128 × 2 次元の 8 bit = 32 KB)。初回の AddPasses でステージングから GPU へ写し、以後は SRV で読む。
		rhi::BufferHandle _blueNoise{};
		rhi::BufferHandle _blueNoiseStaging{};
		rhi::PipelineAccess _blueNoiseAccess{ rhi::PipelineAccess::Undefined };
		bool _blueNoiseUploaded{ false };
	};
}
