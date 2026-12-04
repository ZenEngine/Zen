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
		// ダンプ先(コマンドラインの --crash-dump-dir=<dir> か SetCrashDumpDirectory)があればそこへミニダンプを残して、
		// 例外コードを終了コードに終える。プロセスに 1 回(2 回目以降は何もしない)。WindowsCrashHandler.cpp。
		static void InstallCrashHandler() noexcept;

		// 未処理例外のミニダンプ先(<dir>\<exe 名>-<pid>.dmp)。nullptr / 空 = 書かない。InstallCrashHandler は
		// コマンドラインの --crash-dump-dir=<dir> をこれへ入れる。クラッシュ時に読むだけなので、設定は落ちる前に済ませること。
		static void SetCrashDumpDirectory(const wchar_t* directory) noexcept;

		// プロセスのコマンドライン(GetCommandLineW)から `--name` / `--name=value` を探す。name は先頭の `--` を含む。
		// あれば true(値は outValue へ。値なしは空文字列。outValue は nullptr 可 = 有無だけ見る)。値が valueCapacity に
		// 収まらなければ false。空白を含む値は "--name=値" か --name="値" と渡す。ヒープを使わない。
		// CommandLine::Get() を Parse していないプロセス(テスト exe)や、ライブラリの奥から起動時の指定を読むために使う
		// (環境変数は使わない。AGENTS.md §7)。
		[[nodiscard]] static bool FindCommandLineOption(const wchar_t* name, wchar_t* outValue, size_t valueCapacity) noexcept;
		// 同じ探索を、渡したコマンドライン文字列に対して行う(FindCommandLineOption の本体。テストから直接確かめる)。
		[[nodiscard]] static bool FindOptionInCommandLine(const wchar_t* commandLine, const wchar_t* name, wchar_t* outValue,
			size_t valueCapacity) noexcept;

		// プロセスの起動引数(exe 名を除く)を UTF-8 にして 1 つずつ visitor へ渡す(CommandLine::ParseProcess 用)。
		// 取れない・UTF-16 として不正な引数がある時は false(その時 visitor は途中まで呼ばれていることがある)。
		using CommandLineArgumentVisitor = void (*)(void* context, std::u8string_view argument);
		[[nodiscard]] static bool EnumerateCommandLineArguments(CommandLineArgumentVisitor visitor, void* context);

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
