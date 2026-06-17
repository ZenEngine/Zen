#pragma once
#include <ZnRhi/RhiApi.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

/**
* GPUプロファイラの統一抽象(UE方式: コンパイル時フロア + 実行時の排他選択)。
*
* バックエンドは「コンパイル時に利用可能なもの」が決まり、実行時に1つだけ選ばれる:
*   - PIX  : USE_PIX(非Retail)で利用可能。区間マーカー(CommandContext::BeginEvent/EndEvent)。
*   - Tracy: TRACY_ENABLE(現状Debug)で利用可能。D3D12タイムスタンプによるGPUタイムライン。
* 選択は起動時のコマンドラインで排他に確定する(--attachPIX / --trace=...,gpu。CreateDevice内)。
* PIXとTracyを同時に走らせない: キャプチャ汚染と相互の計測ノイズを避けるため。
*
* 描画コードは ZEN_GPU_EVENT(context, name) 一本だけ使う。中身は選ばれたバックエンドへ落ちる。
* Retail等(どちらも無効)では丸ごと消える。
*
*   void ExecutePass(...)
*   {
*       ZEN_GPU_EVENT(commandContext, pass.name); // PIXの区間名 兼 TracyのGPUゾーン名
*       ...draws...
*   }
*
* 注意: Tracyはゾーン終端で ResolveQueryData する。レンダーパス内では不可なので、
* ゾーンは BeginRendering〜EndRendering を内側に含む「パス粒度」で使うこと。
*/

// GPU プロファイラの実装は現状 D3D12 バックエンドにしか無い(タイムスタンプ/PIX マーカーとも D3D12 依存)。
// よって ZEN_RHI_D3D12 のときだけ有効化する。Null 等ほかのバックエンドでは ZEN_GPU_EVENT は丸ごと消える。
#if defined(USE_PIX) && defined(ZEN_RHI_D3D12)
#define ZEN_GPU_PROFILER_PIX 1
#else
#define ZEN_GPU_PROFILER_PIX 0
#endif

#if defined(TRACY_ENABLE) && defined(ZEN_RHI_D3D12)
#define ZEN_GPU_PROFILER_TRACY 1
#else
#define ZEN_GPU_PROFILER_TRACY 0
#endif

#define ZEN_GPU_PROFILER_ENABLED (ZEN_GPU_PROFILER_PIX || ZEN_GPU_PROFILER_TRACY)

// GpuProfilerBackend は ZnRhi/RhiTypes.h で定義(DeviceDescが持ち、Deviceが保持する)。

#if ZEN_GPU_PROFILER_ENABLED

#include <ZnRhi/D3D12/CommandContextD3D12.h>
#include <ZnRhi/D3D12/DeviceD3D12.h>

#if ZEN_GPU_PROFILER_TRACY
#include <ZnCore/Misc/ThirdPartyWarnings.h>
ZEN_THIRD_PARTY_INCLUDES_START
#include <tracy/TracyD3D12.hpp>
ZEN_THIRD_PARTY_INCLUDES_END
#include <cstring>
#include <optional>
#endif

namespace zen::rhi
{
	/**
	* 選ばれた1バックエンドへGPU区間を出すRAIIスコープ。
	* ctorで開始(PIXイベント開始 or Tracyゾーン開始のタイムスタンプ記録)、dtorで終了。
	*/
	class ScopedGpuEvent final
	{
	public:
		ScopedGpuEvent(
			[[maybe_unused]] CommandContextD3D12& context,
			[[maybe_unused]] const char8_t* name,
			[[maybe_unused]] uint32_t line,
			[[maybe_unused]] const char* file,
			[[maybe_unused]] const char* function) noexcept
		{
			[[maybe_unused]] const char8_t* const safeName{ name ? name : u8"<unnamed>" };

			// PIXの区間マーカーは常時オン(USE_PIXビルド)。安価で、DREDのブレッドクラム文脈(パス名)と
			// PIXキャプチャのラベルが利用する。バックエンド選択とは独立(UEのSCOPED_DRAW_EVENTと同じ)。
#if ZEN_GPU_PROFILER_PIX
			_pixContext = &context;
			context.BeginEvent(safeName);
#endif

			// Tracyの「計測」(タイムスタンプクエリ)だけを backend==Tracy のときに行う。排他はここで担保する:
			// コンテキストもTracy時のみ生成しているため、PIXキャプチャ実行時はクエリ/Resolveがコマンド
			// ストリームに一切入らず、キャプチャは純粋に保たれる。マーカー(上)は汚染しない。
#if ZEN_GPU_PROFILER_TRACY
			// TracyコンテキストはGraphicsキュー用に1つ。Graphics記録のみ計測する
			// (Compute/Copyキューのゾーンは別コンテキストが要るため将来対応)。
			if (context.GetDevice().GetGpuProfilerBackend() == GpuProfilerBackend::Tracy
				&& context.GetQueueType() == CommandQueueType::Graphics)
			{
				if (auto* const gpuContext{ context.GetDevice().GetGpuProfilingContext() })
				{
					// パス名は実行時に決まるため、ソースロケーションを動的確保するtransientゾーンを使う。
					const char* const nameChars{ reinterpret_cast<const char*>(safeName) };
					_tracyZone.emplace(
						gpuContext,
						line, file, std::strlen(file),
						function, std::strlen(function),
						nameChars, std::strlen(nameChars),
						context.GetD3D12CommandList(),
						true);
				}
			}
#endif
		}

		~ScopedGpuEvent()
		{
#if ZEN_GPU_PROFILER_TRACY
			// Tracy終端(EndQuery + ResolveQueryData)を先に、PIX終端を後に積む(入れ子が正しく閉じる)。
			_tracyZone.reset();
#endif
#if ZEN_GPU_PROFILER_PIX
			if (_pixContext)
			{
				_pixContext->EndEvent();
			}
#endif
		}

		ScopedGpuEvent(const ScopedGpuEvent&) = delete;
		ScopedGpuEvent& operator=(const ScopedGpuEvent&) = delete;
		ScopedGpuEvent(ScopedGpuEvent&&) = delete;
		ScopedGpuEvent& operator=(ScopedGpuEvent&&) = delete;

	private:
#if ZEN_GPU_PROFILER_PIX
		CommandContextD3D12* _pixContext{ nullptr };
#endif
#if ZEN_GPU_PROFILER_TRACY
		std::optional<tracy::D3D12ZoneScope> _tracyZone{};
#endif
	};
}

#define ZEN_GPU_EVENT_CONCAT_INNER(a, b) a##b
#define ZEN_GPU_EVENT_CONCAT(a, b) ZEN_GPU_EVENT_CONCAT_INNER(a, b)

/** GPU区間スコープ。contextはrhi::CommandContext、nameはconst char8_t*(リテラルでも変数でも可)。 */
#define ZEN_GPU_EVENT(context, name) \
	::zen::rhi::ScopedGpuEvent ZEN_GPU_EVENT_CONCAT(_zenGpuEvent_, __LINE__){ \
		(context), (name), static_cast<uint32_t>(__LINE__), __FILE__, __FUNCTION__ }

#else // ZEN_GPU_PROFILER_ENABLED == 0

#define ZEN_GPU_EVENT(context, name) ((void)0)

#endif
