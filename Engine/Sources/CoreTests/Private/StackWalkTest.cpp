#include <gtest/gtest.h>

#include <ZnCore/Hal/PlatformStackWalk.h>

#include <cstdint>
#include <cstring>
#include <string_view>

#if defined(_WIN32)
namespace
{
	struct CapturedStack final
	{
		void* frames[16]{};
		uint32_t count{ 0 };
	};

	__declspec(noinline) CapturedStack CaptureHere()
	{
		CapturedStack stack{};
		stack.count = zen::PlatformStackWalk::Capture(stack.frames, 16, 0);
		return stack;
	}
}

TEST(StackWalkTest, CaptureStartsAtCallerAndResolvesFunctionFileAndLine)
{
	const CapturedStack stack{ CaptureHere() };
	ASSERT_GE(stack.count, 2u);

	zen::StackFrameSymbol symbols[16]{};
	zen::PlatformStackWalk::Symbolize(stack.frames, stack.count, symbols);

	// #0 = Capture を呼んだ関数(skip=0)。
	EXPECT_NE(std::string_view{ symbols[0].function }.find("CaptureHere"), std::string_view::npos) << symbols[0].function;
	EXPECT_NE(std::string_view{ symbols[0].file }.find("StackWalkTest.cpp"), std::string_view::npos) << symbols[0].file;
	EXPECT_GT(symbols[0].line, 0u);
	EXPECT_NE(symbols[0].moduleName[0], '\0');
	EXPECT_NE(symbols[0].moduleBase, 0u);
	EXPECT_GE(symbols[0].address, symbols[0].moduleBase);

	// #1 = このテスト本体。
	EXPECT_NE(std::string_view{ symbols[1].function }.find("CaptureStartsAtCaller"), std::string_view::npos)
		<< symbols[1].function;
}

TEST(StackWalkTest, SkipFramesDropsInnermostFrames)
{
	void* all[16]{};
	void* skipped[16]{};
	const uint32_t allCount{ zen::PlatformStackWalk::Capture(all, 16, 0) };
	const uint32_t skippedCount{ zen::PlatformStackWalk::Capture(skipped, 16, 1) };
	ASSERT_GE(allCount, 2u);
	ASSERT_GE(skippedCount, 1u);
	// skip=1 の先頭は skip=0 の 2 番目と同じ関数(呼び出し元)。戻り先アドレスなので同一。
	EXPECT_EQ(skipped[0], all[1]);
}
#endif
