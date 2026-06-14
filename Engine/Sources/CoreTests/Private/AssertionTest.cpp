#include <gtest/gtest.h>

#include <ZnCore/AssertionMacros.h>

#include <string>

namespace
{
	constexpr int ValidateAssertionsInConstantEvaluation(const int value)
	{
		ZEN_ASSERT(value > 0);
		ZEN_ASSERT_MSG(value > 0, "value must be positive");
		ZEN_EXPECTS(value > 0);
		ZEN_EXPECTS_MSG(value > 0, "value must be positive");
		ZEN_CHECK(value > 0);
		ZEN_CHECK_MSG(value > 0, "value must be positive");
		const bool verified = ZEN_VERIFY(value > 0);
		const bool verifiedWithMessage = ZEN_VERIFY_MSG(value > 0, "value must be positive");
		const bool ensured = ZEN_ENSURE(value > 0);
		const bool ensuredWithMessage = ZEN_ENSURE_MSG(value > 0, "value must be positive");
		return verified && verifiedWithMessage && ensured && ensuredWithMessage ? value : 0;
	}

	static_assert(ValidateAssertionsInConstantEvaluation(42) == 42);

	struct CapturedAssertion
	{
		zen::AssertionKind kind{};
		std::string expression{};
		std::string message{};
		std::string file{};
		std::string function{};
		unsigned int line{};
		unsigned long long threadId{};
		int count{};
	};

	CapturedAssertion GCapturedAssertion{};

	zen::AssertionAction CaptureAssertion(const zen::AssertionFailure& failure) noexcept
	{
		GCapturedAssertion.kind = failure.kind;
		GCapturedAssertion.expression = failure.expression;
		GCapturedAssertion.message = failure.message;
		GCapturedAssertion.file = failure.location.file_name();
		GCapturedAssertion.function = failure.location.function_name();
		GCapturedAssertion.line = failure.location.line();
		GCapturedAssertion.threadId = failure.threadId;
		++GCapturedAssertion.count;
		return zen::AssertionAction::Continue;
	}

	class AssertionHandlerScope final
	{
	public:
		AssertionHandlerScope()
			: _previous{ zen::SetAssertionHandler(&CaptureAssertion) }
		{
			GCapturedAssertion = {};
		}

		~AssertionHandlerScope()
		{
			[[maybe_unused]] const auto replaced = zen::SetAssertionHandler(_previous);
		}

	private:
		zen::AssertionHandler _previous;
	};
}

TEST(AssertionTest, CapturesExpressionMessageAndSourceLocation)
{
	AssertionHandlerScope handlerScope;

	ZEN_CHECK_MSG(2 + 2 == 5, "Expected %d but got %d", 5, 4);

	EXPECT_EQ(GCapturedAssertion.kind, zen::AssertionKind::Check);
	EXPECT_EQ(GCapturedAssertion.expression, "2 + 2 == 5");
	EXPECT_EQ(GCapturedAssertion.message, "Expected 5 but got 4");
	EXPECT_NE(GCapturedAssertion.file.find("AssertionTest.cpp"), std::string::npos);
	EXPECT_FALSE(GCapturedAssertion.function.empty());
	EXPECT_GT(GCapturedAssertion.line, 0u);
	EXPECT_NE(GCapturedAssertion.threadId, 0u);
	EXPECT_EQ(GCapturedAssertion.count, 1);
}

TEST(AssertionTest, VerifyEvaluatesExpressionOnceAndReturnsResult)
{
	AssertionHandlerScope handlerScope;
	int evaluations = 0;

	const bool passed = ZEN_VERIFY(++evaluations == 1);
	const bool failed = ZEN_VERIFY(++evaluations == 3);

	EXPECT_TRUE(passed);
	EXPECT_FALSE(failed);
	EXPECT_EQ(evaluations, 2);
#if ZEN_ENABLE_ASSERT
	EXPECT_EQ(GCapturedAssertion.kind, zen::AssertionKind::Verify);
	EXPECT_EQ(GCapturedAssertion.count, 1);
#else
	EXPECT_EQ(GCapturedAssertion.count, 0);
#endif
}

#if ZEN_ENABLE_ASSERT
TEST(AssertionTest, EnsureReportsOnlyOncePerCallSite)
{
	AssertionHandlerScope handlerScope;

	for (int index = 0; index < 3; ++index)
	{
		EXPECT_FALSE(ZEN_ENSURE_MSG(false, "Repeated failure %d", index));
	}

	EXPECT_EQ(GCapturedAssertion.kind, zen::AssertionKind::Ensure);
	EXPECT_EQ(GCapturedAssertion.message, "Repeated failure 0");
	EXPECT_EQ(GCapturedAssertion.count, 1);
}

TEST(AssertionTest, AssertAndExpectsUseDistinctKinds)
{
	AssertionHandlerScope handlerScope;

	ZEN_ASSERT(false);
	EXPECT_EQ(GCapturedAssertion.kind, zen::AssertionKind::Assert);

	ZEN_EXPECTS_MSG(false, "Contract failed");
	EXPECT_EQ(GCapturedAssertion.kind, zen::AssertionKind::Expects);
	EXPECT_EQ(GCapturedAssertion.message, "Contract failed");
	EXPECT_EQ(GCapturedAssertion.count, 2);
}
#endif
