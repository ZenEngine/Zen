#include <ZnCore/Windows/WindowsStackWalk.h>

#include <Windows.h>
#include <DbgHelp.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>

#pragma comment(lib, "dbghelp.lib")

namespace zen
{
	namespace
	{
		// DbgHelp 全体を守るロック。Tracy からも ZenDbgHelpLock/Unlock 経由で取られる(再入あり)。
		[[nodiscard]] std::recursive_timed_mutex& DbgHelpMutex() noexcept
		{
			static std::recursive_timed_mutex mutex{};
			return mutex;
		}

		// Tracy のシンボル解決スレッドは起動直後に全モジュールの PDB を読むため長くロックを持ちうる。
		// assert の報告を無期限に止めないよう、待ちきれなければ関数名なし(モジュール+オフセット)で出す。
		constexpr std::chrono::seconds DbgHelpLockTimeout{ 10 };

		bool GSymInitialized{ false }; // DbgHelpMutex の下でだけ触る

		void EnsureSymInitializedLocked() noexcept
		{
			if (GSymInitialized)
			{
				return;
			}
			::SymSetOptions(::SymGetOptions() | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS);
			// Tracy が先に初期化していれば FALSE が返るが、その状態のまま使える(所有は先着・解放は誰もしない)。
			(void)::SymInitialize(::GetCurrentProcess(), nullptr, TRUE);
			GSymInitialized = true;
		}

		void CopyUtf8(const wchar_t* const source, char* const destination, const size_t capacity) noexcept
		{
			destination[0] = '\0';
			if (source == nullptr || capacity == 0)
			{
				return;
			}
			const int32_t written{ ::WideCharToMultiByte(CP_UTF8, 0, source, -1, destination,
				static_cast<int32_t>(capacity), nullptr, nullptr) };
			if (written <= 0)
			{
				destination[0] = '\0'; // 収まらない等。途中まで書かれていても捨てる
			}
			destination[capacity - 1] = '\0';
		}

		// DbgHelp を使わずにモジュール名と基底アドレスを埋める(ロックが取れなくても出せる情報)。
		void FillModule(const void* const address, StackFrameSymbol& symbol) noexcept
		{
			HMODULE module{ nullptr };
			if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					static_cast<LPCWSTR>(address), &module) == FALSE)
			{
				return;
			}
			symbol.moduleBase = reinterpret_cast<uint64_t>(module);

			wchar_t path[MAX_PATH]{};
			const DWORD length{ ::GetModuleFileNameW(module, path, MAX_PATH) };
			if (length == 0 || length >= MAX_PATH)
			{
				return;
			}
			const wchar_t* name{ path };
			for (const wchar_t* cursor{ path }; *cursor != L'\0'; ++cursor)
			{
				if (*cursor == L'\\' || *cursor == L'/')
				{
					name = cursor + 1;
				}
			}
			CopyUtf8(name, symbol.moduleName, sizeof(symbol.moduleName));
		}

		void ResolveLocked(const HANDLE process, const void* const address, StackFrameSymbol& symbol) noexcept
		{
			const DWORD64 address64{ reinterpret_cast<DWORD64>(address) };

			alignas(SYMBOL_INFOW) unsigned char buffer[sizeof(SYMBOL_INFOW) + MAX_SYM_NAME * sizeof(wchar_t)]{};
			auto* const info{ reinterpret_cast<SYMBOL_INFOW*>(buffer) };
			info->SizeOfStruct = sizeof(SYMBOL_INFOW);
			info->MaxNameLen = MAX_SYM_NAME;
			DWORD64 displacement{ 0 };
			if (::SymFromAddrW(process, address64, &displacement, info) != FALSE)
			{
				CopyUtf8(info->Name, symbol.function, sizeof(symbol.function));
			}

			IMAGEHLP_LINEW64 line{};
			line.SizeOfStruct = sizeof(line);
			DWORD lineDisplacement{ 0 };
			if (::SymGetLineFromAddrW64(process, address64, &lineDisplacement, &line) != FALSE)
			{
				CopyUtf8(line.FileName, symbol.file, sizeof(symbol.file));
				symbol.line = line.LineNumber;
			}
		}
	}

	uint32_t WindowsStackWalk::Capture(void** const frames, const uint32_t maxFrames, const uint32_t skipFrames) noexcept
	{
		if (frames == nullptr || maxFrames == 0)
		{
			return 0;
		}
		// 古い OS の制約(skip + count < 63)に合わせて上限を切る。+1 は Capture 自身のフレーム。
		const uint32_t skip{ (std::min)(skipFrames + 1u, 62u) };
		const uint32_t count{ (std::min)(maxFrames, 62u - skip) };
		return ::RtlCaptureStackBackTrace(skip, count, frames, nullptr);
	}

	void WindowsStackWalk::Symbolize(const void* const* const frames, const uint32_t count, StackFrameSymbol* const outSymbols) noexcept
	{
		for (uint32_t index{ 0 }; index < count; ++index)
		{
			outSymbols[index] = StackFrameSymbol{};
			outSymbols[index].address = reinterpret_cast<uint64_t>(frames[index]);
			FillModule(frames[index], outSymbols[index]);
		}

		std::recursive_timed_mutex& mutex{ DbgHelpMutex() };
		if (!mutex.try_lock_for(DbgHelpLockTimeout))
		{
			return;
		}
		const HANDLE process{ ::GetCurrentProcess() };
		EnsureSymInitializedLocked();
		// Tracy が後から SymSetOptions で上書きしても行番号だけは要る。初期化後にロードされた DLL も拾う。
		::SymSetOptions(::SymGetOptions() | SYMOPT_LOAD_LINES);
		(void)::SymRefreshModuleList(process);
		for (uint32_t index{ 0 }; index < count; ++index)
		{
			ResolveLocked(process, frames[index], outSymbols[index]);
		}
		mutex.unlock();
	}

	bool WindowsStackWalk::TryLockDbgHelp(const uint32_t timeoutMilliseconds) noexcept
	{
		return DbgHelpMutex().try_lock_for(std::chrono::milliseconds{ timeoutMilliseconds });
	}

	void WindowsStackWalk::UnlockDbgHelp() noexcept
	{
		DbgHelpMutex().unlock();
	}
}

// Tracy の DbgHelp 呼び出しを同じロックへ合流させる口(Tracy.sharpmake.cs: TRACY_DBGHELP_LOCK=ZenDbgHelp)。
// Tracy は Init を 1 回呼んでから Lock/Unlock を対で使う。ロックは関数ローカル static。
//
// Init は Tracy のシンボルスレッドが、起動時のドライバ/全モジュールのシンボル先読みを判定する**直前**に呼ぶ
// (TracyCallstack.cpp の InitCallstack)。ここで TRACY_NO_DBGHELP_INIT_LOAD=1 を立て、先読みを止めて必要時の読み込みにする。
// 先読みはビルド直後の pdb で数分以上終わらないことがあり、プロセス終了(~Profiler)がその完了を待つため、
// 短命なプロセス(テスト exe)が終了時に止まる(2026-10-03、Profile で再現: 先読みあり = 5 分以上 / なし = 4 秒)。
// 明示的に設定済み(例: 先読みを試したい TRACY_NO_DBGHELP_INIT_LOAD=0)なら上書きしない。
extern "C" void ZenDbgHelpInit()
{
	wchar_t existing[4]{};
	if (::GetEnvironmentVariableW(L"TRACY_NO_DBGHELP_INIT_LOAD", existing, 4) == 0)
	{
		(void)::SetEnvironmentVariableW(L"TRACY_NO_DBGHELP_INIT_LOAD", L"1");
	}
}

extern "C" void ZenDbgHelpLock()
{
	zen::DbgHelpMutex().lock();
}

extern "C" void ZenDbgHelpUnlock()
{
	zen::DbgHelpMutex().unlock();
}
