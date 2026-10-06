// 無人実行の自己検証: 意図的な assert / abort / クラッシュを子プロセス(gtest death test)で起こし、
// 「窓で止まらない」「診断が残る」「失敗として返る(非ゼロ終了)」を確かめる。
// 窓が出る退行があれば子が終わらず、このテストは Verify.ps1 のタイムアウトで TIMEOUT になる。
// ハング(外側の監視)の自己検証は Verify.ps1 -SelfTest が UnattendedProbe.DISABLED_HangsForever で行う。
#include <gtest/gtest.h>

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Hal/PlatformMisc.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>

#if defined(_WIN32)
#include <Windows.h>
#include <DbgHelp.h>
#include <TlHelp32.h>
#include <crtdbg.h>

#pragma comment(lib, "dbghelp.lib")
#endif

#if GTEST_HAS_DEATH_TEST && defined(_WIN32)
namespace
{
	// 終了コード: abort() は 3。未処理の SEH 例外はその例外コードがそのまま終了コードになる。
	constexpr int32_t AbortExitCode{ 3 };

	class UnattendedDeathTest : public ::testing::Test
	{
	protected:
		void SetUp() override
		{
			// Tracy・スレッドプールなどスレッドがいる exe なので、子は exe の再実行から始める方式にする。
			GTEST_FLAG_SET(death_test_style, "threadsafe");
		}
	};

	__declspec(noinline) void TriggerCheckFailure()
	{
		const volatile bool condition{ false };
		ZEN_CHECK_MSG(condition, u8"unattended probe");
	}

	__declspec(noinline) void CrashOnWorkerThread()
	{
		// テスト本体のスレッドだと gtest の SEH 捕捉に吸われるので、捕捉の無いワーカーで落とす。
		std::thread worker{ []
		{
			volatile int32_t* const pointer{ nullptr };
			*pointer = 1;
		} };
		worker.join();
	}

#pragma warning(push)
#pragma warning(disable : 4717) // 全経路で再帰(わざとスタックを使い切る)
	__declspec(noinline) uint64_t Recurse(const uint64_t depth)
	{
		volatile uint8_t padding[4096]{};
		padding[0] = static_cast<uint8_t>(depth);
		return Recurse(depth + 1) + padding[0];
	}
#pragma warning(pop)

	__declspec(noinline) void OverflowStackOnWorkerThread()
	{
		std::thread worker{ [] { (void)Recurse(0); } };
		worker.join();
	}

	struct DumpException final
	{
		bool found{ false };
		uint32_t code{ 0 };
		uint32_t threadId{ 0 };
		uint64_t address{ 0 };
		uint32_t contextSize{ 0 };
		uint64_t contextRip{ 0 };      // 例外ストリームの CONTEXT の命令アドレス(落ちた所 = 例外アドレスのはず)
		std::wstring threadName{};     // 例外ストリームのスレッド ID をスレッド名の一覧で引いた名前
	};

	constexpr wchar_t CrashProbeThreadName[]{ L"ZenCrashProbe" };

	[[nodiscard]] DumpException ReadDumpException(const std::filesystem::path& path)
	{
		DumpException result{};
		const HANDLE file{ ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr) };
		if (file == INVALID_HANDLE_VALUE)
		{
			return result;
		}
		const HANDLE mapping{ ::CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr) };
		void* const view{ mapping != nullptr ? ::MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0) : nullptr };
		if (view != nullptr)
		{
			MINIDUMP_DIRECTORY* directory{ nullptr };
			void* stream{ nullptr };
			ULONG size{ 0 };
			if (::MiniDumpReadDumpStream(view, ExceptionStream, &directory, &stream, &size) != FALSE &&
				size >= sizeof(MINIDUMP_EXCEPTION_STREAM))
			{
				const auto* const exception{ static_cast<const MINIDUMP_EXCEPTION_STREAM*>(stream) };
				result.found = true;
				result.code = exception->ExceptionRecord.ExceptionCode;
				result.threadId = exception->ThreadId;
				result.address = exception->ExceptionRecord.ExceptionAddress;
				result.contextSize = exception->ThreadContext.DataSize;
				if (exception->ThreadContext.DataSize >= sizeof(CONTEXT))
				{
					CONTEXT context{};
					std::memcpy(&context, static_cast<const uint8_t*>(view) + exception->ThreadContext.Rva, sizeof(CONTEXT));
					result.contextRip = context.Rip;
				}
				void* namesStream{ nullptr };
				ULONG namesSize{ 0 };
				if (::MiniDumpReadDumpStream(view, ThreadNamesStream, &directory, &namesStream, &namesSize) != FALSE &&
					namesSize >= sizeof(MINIDUMP_THREAD_NAME_LIST))
				{
					const auto* const names{ static_cast<const MINIDUMP_THREAD_NAME_LIST*>(namesStream) };
					for (ULONG index{ 0 }; index < names->NumberOfThreadNames; ++index)
					{
						const MINIDUMP_THREAD_NAME& name{ names->ThreadNames[index] };
						if (name.ThreadId == exception->ThreadId)
						{
							const auto* const text{ reinterpret_cast<const MINIDUMP_STRING*>(
								static_cast<const uint8_t*>(view) + name.RvaOfThreadName) };
							result.threadName.assign(text->Buffer, text->Length / sizeof(wchar_t));
						}
					}
				}
			}
			(void)::UnmapViewOfFile(view);
		}
		if (mapping != nullptr)
		{
			::CloseHandle(mapping);
		}
		::CloseHandle(file);
		return result;
	}

	__declspec(noinline) void CrashWithDumpDirectory(const std::filesystem::path& directory)
	{
		// 子の中だけで変える(起動引数 --crash-dump-dir = Verify.ps1 の出力先より、ここでの指定が勝つ)。
		zen::PlatformMisc::SetCrashDumpDirectory(directory.c_str());
		// 落ちるスレッドに名前を付け、ダンプの例外スレッドが報告スレッドではなくこれであることを親で確かめる。
		std::thread worker{ []
		{
			(void)::SetThreadDescription(::GetCurrentThread(), CrashProbeThreadName);
			volatile int32_t* const pointer{ nullptr };
			*pointer = 1;
		} };
		worker.join();
	}

	// death test の子(threadsafe)から見た親 = テストを起動した側のプロセス ID。取れなければ 0。
	[[nodiscard]] DWORD ParentProcessId()
	{
		const HANDLE snapshot{ ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) };
		if (snapshot == INVALID_HANDLE_VALUE)
		{
			return 0;
		}
		DWORD parent{ 0 };
		PROCESSENTRY32W entry{};
		entry.dwSize = sizeof(entry);
		const DWORD self{ ::GetCurrentProcessId() };
		for (BOOL more{ ::Process32FirstW(snapshot, &entry) }; more != FALSE; more = ::Process32NextW(snapshot, &entry))
		{
			if (entry.th32ProcessID == self)
			{
				parent = entry.th32ParentProcessID;
				break;
			}
		}
		::CloseHandle(snapshot);
		return parent;
	}

	__declspec(noinline) void ThrowOnWorkerThread()
	{
		// スレッド関数から抜けた例外は std::terminate → abort()。
		std::thread worker{ [] { throw std::runtime_error{ "unattended probe" }; } };
		worker.join();
	}

	__declspec(noinline) void PassInvalidParameterToCrt()
	{
		// CRT の invalid parameter → (Debug は _CrtDbgReport →)_invoke_watson → __fastfail。
		char destination[4]{};
		const volatile size_t capacity{ sizeof(destination) };
		(void)strcpy_s(destination, capacity, "too long for the buffer");
	}
}

TEST_F(UnattendedDeathTest, CheckFailurePrintsResolvedCallstackAndAborts)
{
	// 診断: スタックの 1 フレーム目が assert を書いた関数に、ファイル名付きで解決されていること。
	EXPECT_EXIT(TriggerCheckFailure(), ::testing::ExitedWithCode(AbortExitCode),
		"#00 .*TriggerCheckFailure  .*UnattendedDeathTest\\.cpp");
}

TEST_F(UnattendedDeathTest, CheckFailureReportsExpressionAndMessage)
{
	EXPECT_EXIT(TriggerCheckFailure(), ::testing::ExitedWithCode(AbortExitCode),
		"\\[Check\\] Expression: condition\nMessage: unattended probe");
}

TEST_F(UnattendedDeathTest, DirectAbortExitsWithoutDialog)
{
	EXPECT_EXIT(std::abort(), ::testing::ExitedWithCode(AbortExitCode), "");
}

TEST_F(UnattendedDeathTest, UnhandledExceptionOnThreadTerminates)
{
	EXPECT_EXIT(ThrowOnWorkerThread(), ::testing::ExitedWithCode(AbortExitCode), "");
}

TEST_F(UnattendedDeathTest, AccessViolationOnThreadExitsWithExceptionCode)
{
	// 診断: 例外コードと、落ちた所から解決したスタック(ラムダは std::thread の呼び出しへインライン化されうるので、
	// 1 フレーム目は包んでいる関数の名前で見る)。
	EXPECT_EXIT(CrashOnWorkerThread(),
		::testing::ExitedWithCode(static_cast<int32_t>(EXCEPTION_ACCESS_VIOLATION)),
		"0xC0000005 \\(ACCESS_VIOLATION\\).*\n\\[crash\\] frames: .*\n.*\n?Callstack:\n  #00 .*CrashOnWorkerThread"); // 間にミニダンプの行があってもよい
}

TEST_F(UnattendedDeathTest, StackOverflowIsReportedFromAnotherThread)
{
	// 落ちたスレッドのスタックは尽きているので、報告は事前に作った別スレッドが書く。
	EXPECT_EXIT(OverflowStackOnWorkerThread(),
		::testing::ExitedWithCode(static_cast<int32_t>(EXCEPTION_STACK_OVERFLOW)),
		"STACK_OVERFLOW\\).*\n\\[crash\\] frames: .*\n.*\n?Callstack:\n.*\n?.*Recurse"); // #00 が __chkstk のことがある
}

TEST_F(UnattendedDeathTest, CrashWritesMiniDumpToRequestedDirectory)
{
	// death test の子(threadsafe)はこのテストを最初から別プロセスで走らせる。出力先は親子で同じでなければならないので、
	// どちらも「親の pid」から作る(親 = 自分の pid、子 = 親プロセスの pid。環境変数では渡さない)。
	const bool isParent{ !::testing::internal::InDeathTestChild() };
	const DWORD ownerProcessId{ isParent ? ::GetCurrentProcessId() : ParentProcessId() };
	ASSERT_NE(ownerProcessId, 0u) << "death test の子が親プロセスの ID を取れない";
	const std::filesystem::path directory{ std::filesystem::temp_directory_path() /
		("ZenCrashDumpTest-" + std::to_string(ownerProcessId)) };
	if (isParent)
	{
		std::filesystem::remove_all(directory);
	}
	EXPECT_EXIT(CrashWithDumpDirectory(directory),
		::testing::ExitedWithCode(static_cast<int32_t>(EXCEPTION_ACCESS_VIOLATION)), "\\.dmp\n");

	uint32_t dumpCount{ 0 };
	std::filesystem::path dumpPath{};
	std::error_code error{};
	for (const auto& entry : std::filesystem::directory_iterator{ directory, error })
	{
		if (entry.path().extension() == ".dmp" && entry.file_size() > 0)
		{
			++dumpCount;
			dumpPath = entry.path();
		}
	}
	EXPECT_EQ(dumpCount, 1u);
	if (!dumpPath.empty())
	{
		// 中身: 例外ストリーム(例外コード・落ちたスレッド・CONTEXT)が入っていること。デバッガの .ecxr がこれを使う。
		const DumpException dumped{ ReadDumpException(dumpPath) };
		EXPECT_TRUE(dumped.found);
		EXPECT_EQ(dumped.code, static_cast<uint32_t>(EXCEPTION_ACCESS_VIOLATION));
		EXPECT_NE(dumped.address, 0u);
		EXPECT_GE(dumped.contextSize, static_cast<uint32_t>(sizeof(CONTEXT)));
		// CONTEXT は落ちた時点のもの(命令アドレス = 例外アドレス)、スレッドは落ちたスレッド(報告スレッドではない)。
		EXPECT_EQ(dumped.contextRip, dumped.address);
		EXPECT_EQ(dumped.threadName, std::wstring{ CrashProbeThreadName });
	}
	std::filesystem::remove_all(directory, error);
}

TEST_F(UnattendedDeathTest, MiniDumpFailureIsReported)
{
	// ダンプを要求されて書けないとき、未指定と区別できるよう理由を出す(ここでは親がファイルなのでディレクトリを作れない)。
	wchar_t exePath[MAX_PATH]{};
	ASSERT_NE(::GetModuleFileNameW(nullptr, exePath, MAX_PATH), 0u);
	const std::filesystem::path impossible{ std::filesystem::path{ exePath } / "crash" };
	EXPECT_EXIT(CrashWithDumpDirectory(impossible),
		::testing::ExitedWithCode(static_cast<int32_t>(EXCEPTION_ACCESS_VIOLATION)), "\\[crash\\] .*CreateDirectoryW .*\n");
}

TEST_F(UnattendedDeathTest, CrtInvalidParameterFastFails)
{
	// __fastfail の終了コードは STATUS_STACK_BUFFER_OVERRUN(0xC0000409)。
	EXPECT_EXIT(PassInvalidParameterToCrt(),
		::testing::ExitedWithCode(static_cast<int32_t>(STATUS_STACK_BUFFER_OVERRUN)), "");
}

#if defined(_DEBUG)
TEST_F(UnattendedDeathTest, CrtDebugAssertGoesToStderrAndContinues)
{
	// _ASSERTE は窓ではなく stderr へ出て、そのまま続行する(続行したことを終了コード 42 で確かめる)。
	EXPECT_EXIT(
		{
			_ASSERTE(std::strlen("") == 1);
			std::exit(42);
		},
		::testing::ExitedWithCode(42), "Assertion failed");
}
#endif
#endif

// Verify.ps1 -SelfTest 専用(DISABLED_ なので通常の実行では走らない)。外側の監視がハングを
// タイムアウトで落とし、このテスト名入りのスタックを残せることを確かめるための対象。
TEST(UnattendedProbe, DISABLED_HangsForever)
{
	for (;;)
	{
		std::this_thread::sleep_for(std::chrono::seconds{ 1 });
	}
}
