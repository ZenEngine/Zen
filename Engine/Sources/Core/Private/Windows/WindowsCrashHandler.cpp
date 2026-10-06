#include <ZnCore/Windows/WindowsMisc.h>
#include <ZnCore/Windows/WindowsStackWalk.h>

#include <Windows.h>
#include <DbgHelp.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>

#pragma comment(lib, "dbghelp.lib")

namespace zen
{
	namespace
	{
		/**
		 * 無人実行の未処理例外ハンドラ(InstallCrashHandler)。
		 *
		 * - 仕事(ミニダンプ・スタックの解決・stderr への出力)は起動時に作っておいた待機スレッドがする。
		 *   落ちたスレッドはスタックが尽きている(スタックオーバーフロー)ことがあり、ローダーロックを持っている
		 *   (DllMain 内)と新しいスレッドは作れないため。落ちたスレッドは合図を送って終わりを待つだけ。
		 * - ヒープは使わない(壊れていることがある)。書き出す文字列は固定長の静的バッファ。
		 * - ダンプは出力先があるときだけ <dir>\<exe 名>-<pid>.dmp へ書く。出力先 = コマンドラインの --crash-dump-dir=<dir>
		 *   (Verify.ps1 / RenderCheck が実行ごとに渡す。InstallCrashHandler が起動時に読む)か SetCrashDumpDirectory。
		 *   環境変数は使わない(AGENTS.md §7)。
		 * - 最後は EXCEPTION_EXECUTE_HANDLER を返し、例外コードを終了コードにしてプロセスを終える(WER は呼ばない)。
		 * - __fastfail(/GS・STL の堅牢化検査など)は例外フィルタを通らないので拾えない。
		 * - Tracy はプロファイラが接続した時点で自分のフィルタに差し替える(前のフィルタへは回さない)。
		 *   接続中のクラッシュは Tracy が受け、ここは呼ばれない(無人実行で Tracy を繋ぐ運用はしない)。
		 * - 落ちたスレッドがローダーロックを持っていると、モジュール名の解決(GetModuleFileNameW 等)で報告スレッドも止まる。
		 *   そのため生アドレスを先に出してからダンプ・解決へ進む(止まってもフィルタの待ち上限で終わる)。
		 */
		constexpr uint32_t MaxCrashFrames{ 48 };
		constexpr DWORD WorkerWaitMilliseconds{ 120'000 };
		constexpr uint32_t DbgHelpLockMilliseconds{ 10'000 };

		struct CrashState final
		{
			HANDLE requestEvent{ nullptr };
			HANDLE doneEvent{ nullptr };
			std::atomic<bool> installed{ false };
			std::atomic<bool> crashing{ false };
			EXCEPTION_POINTERS* exception{ nullptr };
			DWORD threadId{ 0 };
			CONTEXT context{};
			void* frames[MaxCrashFrames]{};
			volatile uint32_t frameCount{ 0 }; // 巻き戻しの途中で落ちても取れた所までは残す
			wchar_t exeName[MAX_PATH]{};       // 起動時に決める(クラッシュ時にローダーロックを取らない)
			StackFrameSymbol symbols[MaxCrashFrames]{};
			char text[16 * 1024]{};
			wchar_t dumpPath[MAX_PATH]{};
			wchar_t dumpDirectory[MAX_PATH]{}; // 空 = ダンプを書かない。落ちる前に決める(クラッシュ時は読むだけ)
			bool dumpDirectoryTooLong{ false }; // 指定されたが長すぎて持てなかった(未指定と区別して報告する)
		};

		CrashState GCrash{};

		void WriteText(const char* const text) noexcept
		{
			WindowsMisc::WriteToStdErr(std::u8string_view{ reinterpret_cast<const char8_t*>(text), std::strlen(text) });
		}

		// 落ちた時点の CONTEXT から巻き戻す(RtlCaptureStackBackTrace は呼んだスレッドのスタックしか取れない)。
		// DbgHelp を使わないのでロックも要らない。
		void UnwindFromContext(CONTEXT context) noexcept
		{
#if defined(_M_X64)
			while (GCrash.frameCount < MaxCrashFrames && context.Rip != 0)
			{
				GCrash.frames[GCrash.frameCount] = reinterpret_cast<void*>(context.Rip);
				GCrash.frameCount = GCrash.frameCount + 1;
				DWORD64 imageBase{ 0 };
				PRUNTIME_FUNCTION const function{ ::RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr) };
				if (function == nullptr)
				{
					// 葉関数(フレームを持たない): 戻り番地はスタックの先頭。
					if (context.Rsp == 0)
					{
						break;
					}
					context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
					context.Rsp += sizeof(DWORD64);
					continue;
				}
				void* handlerData{ nullptr };
				DWORD64 establisherFrame{ 0 };
				(void)::RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, function, &context, &handlerData,
					&establisherFrame, nullptr);
			}
#else
			(void)context;
#endif
		}

		// 報告スレッド自身が落ちると、フィルタは「報告中」として待つだけになる。壊れたスタックを辿る所は SEH で守る。
		[[nodiscard]] uint32_t SafeUnwind() noexcept
		{
			GCrash.frameCount = 0;
			__try
			{
				UnwindFromContext(GCrash.context);
			}
			__except (EXCEPTION_EXECUTE_HANDLER)
			{
				// 壊れたスタック: 取れた所まで使う
			}
			return GCrash.frameCount;
		}

		void SafeSymbolize(const uint32_t count) noexcept
		{
			__try
			{
				WindowsStackWalk::Symbolize(GCrash.frames, count, GCrash.symbols);
			}
			__except (EXCEPTION_EXECUTE_HANDLER)
			{
			}
		}

		[[nodiscard]] const char* ExceptionName(const DWORD code) noexcept
		{
			switch (code)
			{
			case EXCEPTION_ACCESS_VIOLATION: return "ACCESS_VIOLATION";
			case EXCEPTION_STACK_OVERFLOW: return "STACK_OVERFLOW";
			case EXCEPTION_ILLEGAL_INSTRUCTION: return "ILLEGAL_INSTRUCTION";
			case EXCEPTION_INT_DIVIDE_BY_ZERO: return "INT_DIVIDE_BY_ZERO";
			case EXCEPTION_PRIV_INSTRUCTION: return "PRIV_INSTRUCTION";
			case EXCEPTION_IN_PAGE_ERROR: return "IN_PAGE_ERROR";
			case EXCEPTION_BREAKPOINT: return "BREAKPOINT";
			case 0xE06D7363: return "C++ 例外";
			default: return "?";
			}
		}

		// ダンプを要求されていなければ何もしない。要求されて失敗したら理由を failure へ書く(未指定と区別する)。
		void WriteMiniDump(char* const failure, const size_t failureCapacity) noexcept
		{
			failure[0] = '\0';
			GCrash.dumpPath[0] = L'\0';
			if (GCrash.dumpDirectoryTooLong)
			{
				(void)std::snprintf(failure, failureCapacity, "ダンプ先(--crash-dump-dir)が長すぎる(上限 %d 文字)", MAX_PATH - 1);
				return;
			}
			const wchar_t* const directory{ GCrash.dumpDirectory };
			if (directory[0] == L'\0')
			{
				return;
			}
			const int32_t written{ std::swprintf(GCrash.dumpPath, MAX_PATH, L"%ls\\%ls-%lu.dmp", directory, GCrash.exeName,
				::GetCurrentProcessId()) };
			if (written <= 0)
			{
				GCrash.dumpPath[0] = L'\0';
				(void)std::snprintf(failure, failureCapacity, "ダンプのパスが長すぎる");
				return;
			}
			if (::CreateDirectoryW(directory, nullptr) == FALSE && ::GetLastError() != ERROR_ALREADY_EXISTS)
			{
				(void)std::snprintf(failure, failureCapacity, "CreateDirectoryW 失敗 (エラー %lu)", ::GetLastError());
				GCrash.dumpPath[0] = L'\0';
				return;
			}
			const HANDLE file{ ::CreateFileW(GCrash.dumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr) };
			if (file == INVALID_HANDLE_VALUE)
			{
				(void)std::snprintf(failure, failureCapacity, "CreateFileW 失敗 (エラー %lu)", ::GetLastError());
				GCrash.dumpPath[0] = L'\0';
				return;
			}
			// DbgHelp はスレッドセーフでないので共通のロックの下で呼ぶ。落ちたスレッドがロックを持っている
			// (解決の途中で落ちた)と取れないので、そのときはダンプを諦めて理由を残す。
			if (!WindowsStackWalk::TryLockDbgHelp(DbgHelpLockMilliseconds))
			{
				::CloseHandle(file);
				(void)::DeleteFileW(GCrash.dumpPath);
				GCrash.dumpPath[0] = L'\0';
				(void)std::snprintf(failure, failureCapacity, "DbgHelp のロックを取れない(落ちたスレッドが解決中だった可能性)");
				return;
			}
			MINIDUMP_EXCEPTION_INFORMATION info{};
			info.ThreadId = GCrash.threadId;
			info.ExceptionPointers = GCrash.exception;
			info.ClientPointers = FALSE;
			const auto type{ static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo |
				MiniDumpWithUnloadedModules | MiniDumpWithHandleData) };
			const BOOL ok{ ::MiniDumpWriteDump(::GetCurrentProcess(), ::GetCurrentProcessId(), file, type, &info, nullptr, nullptr) };
			const DWORD error{ ::GetLastError() };
			WindowsStackWalk::UnlockDbgHelp();
			::CloseHandle(file);
			if (ok == FALSE)
			{
				(void)::DeleteFileW(GCrash.dumpPath);
				GCrash.dumpPath[0] = L'\0';
				(void)std::snprintf(failure, failureCapacity, "MiniDumpWriteDump 失敗 (HRESULT 0x%08lX)", error);
			}
		}

		void Report() noexcept
		{
			const EXCEPTION_RECORD& record{ *GCrash.exception->ExceptionRecord };
			const uint32_t count{ SafeUnwind() };

			char* const text{ GCrash.text };
			const size_t capacity{ sizeof(GCrash.text) };
			size_t used{ 0 };
			auto append = [&](const int32_t written) noexcept {
				if (written > 0)
				{
					used = (std::min)(capacity - 1, used + static_cast<size_t>(written));
				}
			};
			append(std::snprintf(text + used, capacity - used, "\n[crash] 未処理例外 0x%08lX (%s) スレッド %lu",
				record.ExceptionCode, ExceptionName(record.ExceptionCode), GCrash.threadId));
			if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2)
			{
				const char* const operation{ record.ExceptionInformation[0] == 0 ? "読み取り"
					: record.ExceptionInformation[0] == 1 ? "書き込み" : "実行" };
				append(std::snprintf(text + used, capacity - used, " %s 0x%llx", operation,
					static_cast<unsigned long long>(record.ExceptionInformation[1])));
			}
			append(std::snprintf(text + used, capacity - used, "\n[crash] frames:"));
			for (uint32_t index{ 0 }; index < count; ++index)
			{
				append(std::snprintf(text + used, capacity - used, " %p", GCrash.frames[index]));
			}
			append(std::snprintf(text + used, capacity - used, "\n"));
			// ここまではローダーロックも DbgHelp も使わない。解決・ダンプで止まっても何が起きたかは残る。
			WriteText(text);
			used = 0;
			text[0] = '\0';

			char failure[256]{};
			WriteMiniDump(failure, sizeof(failure));
			if (GCrash.dumpPath[0] != L'\0')
			{
				char path[MAX_PATH * 3]{};
				(void)::WideCharToMultiByte(CP_UTF8, 0, GCrash.dumpPath, -1, path, static_cast<int32_t>(sizeof(path)), nullptr, nullptr);
				append(std::snprintf(text + used, capacity - used, "[crash] ミニダンプ: %s\n", path));
			}
			else if (failure[0] != '\0')
			{
				append(std::snprintf(text + used, capacity - used, "[crash] ミニダンプを書けない: %s\n", failure));
			}
			// ダンプの結果も解決(ローダーロック・DbgHelp を待ちうる)の前に出しておく。
			if (used > 0)
			{
				WriteText(text);
				used = 0;
				text[0] = '\0';
			}

			SafeSymbolize(count);
			append(std::snprintf(text + used, capacity - used, "Callstack:\n"));
			for (uint32_t index{ 0 }; index < count && used + 1 < capacity; ++index)
			{
				const StackFrameSymbol& symbol{ GCrash.symbols[index] };
				const char* const module{ symbol.moduleName[0] != '\0' ? symbol.moduleName : "?" };
				if (symbol.function[0] != '\0' && symbol.line != 0)
				{
					append(std::snprintf(text + used, capacity - used, "  #%02u %s!%s  %s(%u)\n", index, module,
						symbol.function, symbol.file, symbol.line));
				}
				else if (symbol.function[0] != '\0')
				{
					append(std::snprintf(text + used, capacity - used, "  #%02u %s!%s\n", index, module, symbol.function));
				}
				else
				{
					append(std::snprintf(text + used, capacity - used, "  #%02u %s+0x%llx\n", index, module,
						static_cast<unsigned long long>(symbol.address - symbol.moduleBase)));
				}
			}
			WriteText(text);
		}

		DWORD WINAPI CrashWorker(void*) noexcept
		{
			(void)::WaitForSingleObject(GCrash.requestEvent, INFINITE);
			Report();
			(void)::SetEvent(GCrash.doneEvent);
			return 0;
		}

		LONG WINAPI CrashFilter(EXCEPTION_POINTERS* const exception) noexcept
		{
			if (GCrash.crashing.exchange(true, std::memory_order_acq_rel))
			{
				// 2 本目以降(同時に落ちた別スレッド・報告中の再入): 最初の報告が終わるまで止めておく。
				(void)::WaitForSingleObject(GCrash.doneEvent, WorkerWaitMilliseconds);
				return EXCEPTION_EXECUTE_HANDLER;
			}
			GCrash.exception = exception;
			GCrash.threadId = ::GetCurrentThreadId();
			GCrash.context = *exception->ContextRecord;
			(void)::SetEvent(GCrash.requestEvent);
			(void)::WaitForSingleObject(GCrash.doneEvent, WorkerWaitMilliseconds);
			return EXCEPTION_EXECUTE_HANDLER;
		}
	}

	void WindowsMisc::SetCrashDumpDirectory(const wchar_t* const directory) noexcept
	{
		GCrash.dumpDirectoryTooLong = false;
		GCrash.dumpDirectory[0] = L'\0';
		if (directory == nullptr || directory[0] == L'\0')
		{
			return;
		}
		if (std::wcslen(directory) >= MAX_PATH)
		{
			GCrash.dumpDirectoryTooLong = true;
			return;
		}
		(void)::wcsncpy_s(GCrash.dumpDirectory, directory, _TRUNCATE);
	}

	void WindowsMisc::InstallCrashHandler() noexcept
	{
		if (GCrash.installed.exchange(true, std::memory_order_acq_rel))
		{
			return;
		}
		// ダンプ先はコマンドラインから(先に SetCrashDumpDirectory で決めてあればそれを残す)。
		if (GCrash.dumpDirectory[0] == L'\0' && !GCrash.dumpDirectoryTooLong
			&& FindCommandLineOption(L"--crash-dump-dir", nullptr, 0))
		{
			wchar_t directory[MAX_PATH]{};
			if (FindCommandLineOption(L"--crash-dump-dir", directory, MAX_PATH))
			{
				SetCrashDumpDirectory(directory);
			}
			else
			{
				GCrash.dumpDirectoryTooLong = true;
			}
		}
		wchar_t exePath[MAX_PATH]{};
		const DWORD exeLength{ ::GetModuleFileNameW(nullptr, exePath, MAX_PATH) };
		const wchar_t* exeName{ L"process" };
		if (exeLength != 0 && exeLength < MAX_PATH)
		{
			const wchar_t* const slash{ std::wcsrchr(exePath, L'\\') };
			exeName = slash != nullptr ? slash + 1 : exePath;
			if (wchar_t* const dot{ std::wcsrchr(exePath, L'.') }; dot != nullptr && dot > exeName)
			{
				*dot = L'\0';
			}
		}
		(void)::wcsncpy_s(GCrash.exeName, exeName, _TRUNCATE);

		GCrash.requestEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
		GCrash.doneEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (GCrash.requestEvent == nullptr || GCrash.doneEvent == nullptr)
		{
			return;
		}
		// 解決(DbgHelp)とダンプに足りるスタック。落ちたスレッドのスタックは使わない。
		const HANDLE thread{ ::CreateThread(nullptr, 1024 * 1024, &CrashWorker, nullptr, 0, nullptr) };
		if (thread == nullptr)
		{
			return;
		}
		(void)::SetThreadDescription(thread, L"Zen Crash Reporter");
		::CloseHandle(thread);
		(void)::SetUnhandledExceptionFilter(&CrashFilter);
	}
}
