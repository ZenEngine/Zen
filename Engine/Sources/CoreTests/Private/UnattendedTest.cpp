#include <gtest/gtest.h>

#include <ZnCore/Misc/Unattended.h>

#include <atomic>
#include <cstdint>

#if defined(_WIN32)
#include <Windows.h>
#include <crtdbg.h>
#endif

namespace
{
	std::atomic<uint32_t> GHookCalls{ 0 };

	void CountHookCall() noexcept
	{
		GHookCalls.fetch_add(1, std::memory_order_relaxed);
	}
}

// テスト main が EnableUnattendedMode を呼んでいる前提(全テスト exe の規約)。
TEST(UnattendedTest, TestProcessRunsUnattended)
{
	EXPECT_TRUE(zen::IsUnattended());
}

TEST(UnattendedTest, LateRegisteredBinaryIsConfiguredImmediately)
{
	GHookCalls.store(0, std::memory_order_relaxed);
	{
		const zen::UnattendedBinaryRegistration registration{ &CountHookCall };
		EXPECT_EQ(GHookCalls.load(std::memory_order_relaxed), 1u);
	}

	// 登録解除後は再有効化(冪等)でも呼ばれない。
	zen::EnableUnattendedMode();
	EXPECT_EQ(GHookCalls.load(std::memory_order_relaxed), 1u);
}

#if defined(_WIN32)
TEST(UnattendedTest, OsErrorDialogsAreSuppressed)
{
	const UINT mode{ ::GetErrorMode() };
	EXPECT_NE(mode & SEM_FAILCRITICALERRORS, 0u);
	EXPECT_NE(mode & SEM_NOGPFAULTERRORBOX, 0u);
	EXPECT_NE(mode & SEM_NOOPENFILEERRORBOX, 0u);
}

#if defined(_DEBUG)
TEST(UnattendedTest, CrtAssertReportsGoToStderrNotWindow)
{
	// _CRTDBG_REPORT_MODE は設定を変えずに現在値を返す。この exe の CRT(フック経由で設定済み)を見る。
	const int assertMode{ _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_REPORT_MODE) };
	EXPECT_EQ(assertMode & _CRTDBG_MODE_WNDW, 0);
	EXPECT_NE(assertMode & _CRTDBG_MODE_FILE, 0);
	const int errorMode{ _CrtSetReportMode(_CRT_ERROR, _CRTDBG_REPORT_MODE) };
	EXPECT_EQ(errorMode & _CRTDBG_MODE_WNDW, 0);
}
#endif
#endif
