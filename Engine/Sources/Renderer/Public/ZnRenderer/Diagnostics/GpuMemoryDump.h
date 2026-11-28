#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/TextureStreamer.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/VideoMemoryBreakdown.h>
#include <ZnCore/DateTime.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/** 既定から設定された CVar 1 つ(ダンプの capture.changedCVars)。 */
	struct GpuMemoryDumpCVar final
	{
		String name{};
		String value{};
		String setBy{}; // "config" / "userSettings" / "commandLine" / "console"
	};

	/**
	* 撮影条件のうち、ゲームスレッドで集めるもの(ダンプの capture 節)。2 つのダンプを比べるときに「同じ設定で撮ったか」を確かめる。
	* changedCVars = 設定元が Constructor でない CVar(= 誰かが設定した。値が既定と同じでも載る。Hidden は除く)。名前順。
	*/
	struct GpuMemoryDumpCapture final
	{
		std::vector<GpuMemoryDumpCVar> changedCVars{};
		/** 集めた時点で CVar の書き込みが繰り延べ中だった(sim と描画を重ねるモード)= 一覧の値が、書くフレームの描画とずれうる。 */
		bool cvarWritesDeferred{ false };
	};

	/**
	* 撮影条件を集める。ConsoleRegistry を回すので**ゲームスレッドから**呼ぶ(描画側のスレッドから呼ばない)。
	* RenderSystem::RequestGpuMemoryDump が要求の時点で呼び、結果を描画側へ渡す。
	*/
	[[nodiscard]] ZNRENDERER_API GpuMemoryDumpCapture CollectGpuMemoryDumpCapture();

	/**
	* GPU メモリのダンプ(JSON。形式 "zen.gpu-memory" 版 2。Docs/Design/GpuMemoryView.md §4)の入力。
	* どの数字もバックエンド(D3D12 / 将来の別 API)に依らない形で持つ: RHI の VideoMemoryBreakdown(全件)・
	* RenderGraph の一時リソースのプール・テクスチャのストリーミング。無いものは null(その節を書かない)。
	*/
	struct GpuMemoryDumpInput final
	{
		const rhi::VideoMemoryBreakdown* breakdown{ nullptr };               // 必須(CollectVideoMemoryBreakdown(UINT32_MAX) = 全件)
		const RenderGraphResourcePool::MemoryStats* transient{ nullptr };     // RenderGraph の一時リソース(無ければ null)
		const TextureStreamer::Stats* streaming{ nullptr };                   // テクスチャのストリーミング(無ければ null)
		Span<const TextureStreamer::TextureInfo> streamedTextures{};          // ストリーミング中のテクスチャの一覧(streaming があるときだけ書く)
		Span<const TextureStreamer::ViewInfo> views{};                        // 見積もりに使ったビュー(TextureStreamer::LastFrameViews。capture.views)
		const GpuMemoryDumpCapture* capture{ nullptr };                        // 撮影条件(無ければ null = capture には views だけを書く)
		uint64_t frameIndex{ 0 };
		DateTime capturedAt{};
		String backend{};                                                      // 例 "d3d12" / "null"(表示用。読み手は値で分岐しない)
	};

	/** ダンプの JSON を組み立てる。失敗(JSON 生成の失敗)なら空文字列。 */
	[[nodiscard]] ZNRENDERER_API String BuildGpuMemoryDumpJson(const GpuMemoryDumpInput& input);
}
