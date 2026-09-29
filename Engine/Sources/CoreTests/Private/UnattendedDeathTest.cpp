// 無人実行の自己検証: 意図的な assert / abort / クラッシュを子プロセス(gtest death test)で起こし、
// 「窓で止まらない」「診断が残る」「失敗として返る(非ゼロ終了)」を確かめる。
// 窓が出る退行があれば子が終わらず、このテストは Verify.ps1 のタイムアウトで TIMEOUT になる。
// ハング(外側の監視)の自己検証は Verify.ps1 -SelfTest が UnattendedProbe.DISABLED_HangsForever で行う。
#include <gtest/gtest.h>

#include <ZnCore/AssertionMacros.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <thread>

#if defined(_WIN32)
#include <Windows.h>
#include <crtdbg.h>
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
	EXPECT_EXIT(CrashOnWorkerThread(),
		::testing::ExitedWithCode(static_cast<int32_t>(EXCEPTION_ACCESS_VIOLATION)), "");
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
