#include <gtest/gtest.h>

#include <ZnCore/Functional/InplaceFunction.h>

#include <utility>

namespace
{
	using zen::InplaceFunction;

	TEST(InplaceFunctionTest, CallsPlainLambda)
	{
		InplaceFunction<int(int, int)> fn{ [](int a, int b) { return a + b; } };
		EXPECT_EQ(fn(3, 4), 7);
	}

	TEST(InplaceFunctionTest, CapturesByValue)
	{
		int captured{ 10 };
		InplaceFunction<int(int)> fn{ [captured](int x) { return captured + x; } };
		captured = 999; // コピーキャプチャなので影響しない
		EXPECT_EQ(fn(5), 15);
	}

	TEST(InplaceFunctionTest, ReassignReplacesTarget)
	{
		InplaceFunction<int()> fn{ [] { return 1; } };
		EXPECT_EQ(fn(), 1);
		fn = [] { return 2; };
		EXPECT_EQ(fn(), 2);
	}

	TEST(InplaceFunctionTest, MoveTransfersCallable)
	{
		InplaceFunction<int()> a{ [] { return 42; } };
		InplaceFunction<int()> b{ std::move(a) };
		EXPECT_EQ(b(), 42);
	}

	TEST(InplaceFunctionTest, BoolConversion)
	{
		InplaceFunction<void()> empty{};
		EXPECT_FALSE(static_cast<bool>(empty));
		InplaceFunction<void()> set{ [] {} };
		EXPECT_TRUE(static_cast<bool>(set));
	}
}
