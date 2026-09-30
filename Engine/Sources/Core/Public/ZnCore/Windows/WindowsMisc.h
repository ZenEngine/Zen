#pragma once

#include <ZnCore/CoreApi.h>

#include <cstdint>
#include <string_view>

namespace zen
{
	class ZNCORE_API WindowsMisc final
	{
	public:
		[[nodiscard]] static bool IsDebuggerPresent() noexcept;
		static void DebugBreak() noexcept;

		// 無人実行(EnableUnattendedMode)用。OS 由来のモーダル窓(ハードエラー・GPF・WER)をプロセス全体で止める。
		static void SuppressErrorDialogs() noexcept;

		// 無人実行用。未処理例外(アクセス違反・スタックオーバーフロー等)で例外コード・スタックを stderr へ書き、
		// 環境変数 ZEN_CRASH_DUMP_DIR があればそこへミニダンプを残して、例外コードを終了コードに終える。
		// プロセスに 1 回(2 回目以降は何もしない)。WindowsCrashHandler.cpp。
		static void InstallCrashHandler() noexcept;

		// OS thread id for diagnostics and logging.
		[[nodiscard]] static uint64_t CurrentThreadId() noexcept;

		// Pins the calling thread to a CPU selected from workerIndex. Returns false when the OS rejects the mask.
		[[nodiscard]] static bool SetCurrentThreadAffinity(uint32_t workerIndex, uint32_t workerCount) noexcept;

		// UTF-8 を stderr へ。本物のコンソールなら UTF-16(WriteConsoleW)で書くのでコードページ(日本語環境は 932)に
		// 依らず化けない。ファイル/パイプへのリダイレクトは UTF-8 のまま(読む側は UTF-8 で読む約束)。
		// ヒープを使わない(assert・クラッシュ直前の経路からも呼ぶ)。
		static void WriteToStdErr(std::u8string_view utf8Text) noexcept;

		static void LogToDebugger(std::u8string_view utf8Message) noexcept;
		static void LowLevelOutputDebugString(std::u8string_view message) noexcept;
	};

	using PlatformMisc = WindowsMisc;
}
