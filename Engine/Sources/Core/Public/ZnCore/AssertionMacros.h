#pragma once

#include <ZnCore/BuildConfig.h>
#include <ZnCore/CoreApi.h>

#include <source_location>

namespace zen
{
	enum class AssertionKind
	{
		Assert,
		Expects,
		Verify,
		Ensure,
		Check,
	};

	enum class AssertionAction
	{
		Continue,
		Break,
		Abort,
	};

	struct AssertionFailure
	{
		AssertionKind kind;
		const char* expression;
		const char8_t* message;
		std::source_location location;
		unsigned long long threadId;
	};

	using AssertionHandler = AssertionAction(*)(const AssertionFailure&) noexcept;

	[[nodiscard]] ZNCORE_API AssertionHandler SetAssertionHandler(AssertionHandler handler) noexcept;

	ZNCORE_API void ReportAssertionFailure(
		AssertionKind kind,
		const char* expression,
		std::source_location location,
		const char8_t* format = nullptr,
		...) noexcept;
}

#define ZEN_PRIVATE_REPORT_FAILURE_AT(Kind, Expression, Location, Format, ...) \
	::zen::ReportAssertionFailure( \
		::zen::AssertionKind::Kind, #Expression, Location, Format, ##__VA_ARGS__)

#define ZEN_PRIVATE_REPORT_FAILURE(Kind, Expression, Format, ...) \
	ZEN_PRIVATE_REPORT_FAILURE_AT(Kind, Expression, std::source_location::current(), Format, ##__VA_ARGS__)

#define ZEN_PRIVATE_FATAL_ASSERT(Kind, Expression, Format, ...) \
	do \
	{ \
		if (!(Expression)) \
		{ \
			ZEN_PRIVATE_REPORT_FAILURE(Kind, Expression, Format, ##__VA_ARGS__); \
		} \
	} while (false)

#if ZEN_ENABLE_ASSERT
	#define ZEN_ASSERT(Expression) ZEN_PRIVATE_FATAL_ASSERT(Assert, Expression, nullptr)
	#define ZEN_ASSERT_MSG(Expression, Format, ...) \
		ZEN_PRIVATE_FATAL_ASSERT(Assert, Expression, Format, ##__VA_ARGS__)
	#define ZEN_EXPECTS(Expression) ZEN_PRIVATE_FATAL_ASSERT(Expects, Expression, nullptr)
	#define ZEN_EXPECTS_MSG(Expression, Format, ...) \
		ZEN_PRIVATE_FATAL_ASSERT(Expects, Expression, Format, ##__VA_ARGS__)
	#define ZEN_VERIFY(Expression) \
		(!!(Expression) || (ZEN_PRIVATE_REPORT_FAILURE(Verify, Expression, nullptr), false))
	#define ZEN_VERIFY_MSG(Expression, Format, ...) \
		(!!(Expression) || (ZEN_PRIVATE_REPORT_FAILURE(Verify, Expression, Format, ##__VA_ARGS__), false))
	#define ZEN_ENSURE(Expression) \
		(!!(Expression) || (ZEN_PRIVATE_REPORT_FAILURE(Ensure, Expression, nullptr), false))
	#define ZEN_ENSURE_MSG(Expression, Format, ...) \
		(!!(Expression) || (ZEN_PRIVATE_REPORT_FAILURE(Ensure, Expression, Format, ##__VA_ARGS__), false))
#else
	#define ZEN_ASSERT(Expression) ((void)0)
	#define ZEN_ASSERT_MSG(Expression, Format, ...) ((void)0)
	#define ZEN_EXPECTS(Expression) ((void)0)
	#define ZEN_EXPECTS_MSG(Expression, Format, ...) ((void)0)
	#define ZEN_VERIFY(Expression) (!!(Expression))
	#define ZEN_VERIFY_MSG(Expression, Format, ...) (!!(Expression))
	#define ZEN_ENSURE(Expression) (!!(Expression))
	#define ZEN_ENSURE_MSG(Expression, Format, ...) (!!(Expression))
#endif

#define ZEN_CHECK(Expression) ZEN_PRIVATE_FATAL_ASSERT(Check, Expression, nullptr)
#define ZEN_CHECK_MSG(Expression, Format, ...) \
	ZEN_PRIVATE_FATAL_ASSERT(Check, Expression, Format, ##__VA_ARGS__)
#define ZEN_ASSERT_NOENTRY() ZEN_ASSERT_MSG(false, u8"Unreachable code executed")
#define ZEN_CHECK_NOENTRY() ZEN_CHECK_MSG(false, u8"Unreachable code executed")
