#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/PlatformBase/PlatformBaseStackWalk.h>

#include <cstdint>

namespace zen
{
	/**
	 * Windows のスタック取得/解決(契約は PlatformBaseStackWalk)。解決は DbgHelp。
	 *
	 * DbgHelp の所有(Tracy と共存するための約束。WindowsStackWalk.cpp):
	 * - DbgHelp はスレッドセーフでないので、呼び出しは全部 1 本のロックの下。Tracy にも
	 *   TRACY_DBGHELP_LOCK=ZenDbgHelp で同じロックを使わせる。
	 * - SymInitialize は Zen と Tracy のうち先に来た方が行う(後着側の失敗は正常)。SymCleanup は誰も呼ばない
	 *   (プロセス寿命)。オプションは両者とも SYMOPT_LOAD_LINES を前提にする。
	 * - Symbolize はロックを一定時間で諦める。そのときはモジュール+オフセットだけ埋める。
	 */
	class ZNCORE_API WindowsStackWalk final
	{
	public:
		/** 生アドレスを取る。skipFrames=0 は Capture を呼んだ関数自身。戻り値は取れたフレーム数。 */
		[[nodiscard]] static uint32_t Capture(void** frames, uint32_t maxFrames, uint32_t skipFrames) noexcept;

		/** frames[0..count) を outSymbols[0..count) へ解決する。 */
		static void Symbolize(const void* const* frames, uint32_t count, StackFrameSymbol* outSymbols) noexcept;

		/** DbgHelp の共通ロックを直接使う口(MiniDumpWriteDump など Symbolize 以外の DbgHelp 呼び出し用)。成功したら UnlockDbgHelp と対で。 */
		[[nodiscard]] static bool TryLockDbgHelp(uint32_t timeoutMilliseconds) noexcept;
		static void UnlockDbgHelp() noexcept;
	};

	using PlatformStackWalk = WindowsStackWalk;
}
