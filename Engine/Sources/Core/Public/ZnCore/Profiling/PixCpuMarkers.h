#pragma once

/*
CPU 向け PIX マーカー(WinPixEventRuntime)。Profiler.h の PIX バックエンド(ZEN_PROFILE_BACKEND_PIX)専用。

PIX の Timing Capture では、CPU スレッドのタイムラインにこの区間(PIXBeginEvent/PIXEndEvent)が並ぶ。
GPU 側は Rhi の ZEN_GPU_EVENT(command list への PIXBeginEvent)が別途出しており、両者が 1 つの
Timing Capture に CPU+GPU として揃う。

このヘッダは PIX バックエンド選択時のみ include される(Profiler.h 側で分岐)。pix3.h/Windows.h の
重い include をエンジン全体へ広げないため、ここに隔離している。
*/

#if defined(USE_PIX)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <pix3.h>

namespace zen::profiling
{
	/** CPU 区間の RAII。ctor で PIXBeginEvent、dtor で PIXEndEvent。名前は実行時文字列でも可。 */
	class ScopedPixCpuEvent final
	{
	public:
		explicit ScopedPixCpuEvent(const char* name) noexcept
		{
			PIXBeginEvent(PIX_COLOR_DEFAULT, "%s", name ? name : "<unnamed>");
		}

		ScopedPixCpuEvent(UINT64 color, const char* name) noexcept
		{
			PIXBeginEvent(color, "%s", name ? name : "<unnamed>");
		}

		~ScopedPixCpuEvent() { PIXEndEvent(); }

		ScopedPixCpuEvent(const ScopedPixCpuEvent&) = delete;
		ScopedPixCpuEvent& operator=(const ScopedPixCpuEvent&) = delete;
		ScopedPixCpuEvent(ScopedPixCpuEvent&&) = delete;
		ScopedPixCpuEvent& operator=(ScopedPixCpuEvent&&) = delete;
	};
}

#define ZEN_PIX_CPU_CONCAT_INNER(a, b) a##b
#define ZEN_PIX_CPU_CONCAT(a, b) ZEN_PIX_CPU_CONCAT_INNER(a, b)

/** 名前付き CPU 区間(スコープ終端まで)。name は const char*(リテラル/変数どちらでも)。 */
#define ZEN_PIX_CPU_ZONE(name) \
	::zen::profiling::ScopedPixCpuEvent ZEN_PIX_CPU_CONCAT(_zenPixCpu_, __LINE__){ (name) }

/** 色付き CPU 区間。color は 0xRRGGBB(Tracy 互換)。PIX_COLOR(r,g,b) へ分解して渡す。 */
#define ZEN_PIX_CPU_ZONE_COLOR(name, color) \
	::zen::profiling::ScopedPixCpuEvent ZEN_PIX_CPU_CONCAT(_zenPixCpu_, __LINE__){ \
		static_cast<UINT64>(PIX_COLOR( \
			static_cast<BYTE>(((color) >> 16) & 0xFF), \
			static_cast<BYTE>(((color) >> 8) & 0xFF), \
			static_cast<BYTE>((color) & 0xFF))), \
		(name) }

/** CPU タイムラインの単発マーカー(区間ではない点イベント)。 */
#define ZEN_PIX_CPU_MARKER(name) PIXSetMarker(PIX_COLOR_DEFAULT, "%s", (name))

#endif // USE_PIX
