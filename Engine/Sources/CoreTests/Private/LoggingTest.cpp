#include <ZnCore/Containers/String.h>
#include <ZnCore/Strings/Format.h>
#include <cstddef>
#include <ZnCore/Containers/StringView.h>
#include <gtest/gtest.h>

#include <ZnCore/Logging/Log.h>

#include <array>
#include <string>

namespace
{
	using TestLogCategory = zen::TLogCategory<
		zen::LogLevelFilter::Info,
		zen::LogLevelFilter::All>;

	struct CapturedLog final
	{
		zen::Utf8String message;
		std::array<zen::Utf8String, 4> names;
		std::array<zen::Utf8String, 4> values;
		std::array<zen::FormatValueType, 4> types{};
		size_t fieldCount{ 0 };
	};

	void CaptureStructured(
		const zen::LogCategoryBase&,
		const zen::LogLevel,
		const zen::Utf8StringView message,
		const zen::FormatFieldView* fields,
		const size_t fieldCount,
		void* context) noexcept
	{
		CapturedLog& captured{ *static_cast<CapturedLog*>(context) };
		captured.message = message;
		captured.fieldCount = fieldCount;
		for (size_t index{ 0 }; index < fieldCount; ++index)
		{
			captured.names[index] = fields[index].name;
			captured.values[index] = fields[index].value;
			captured.types[index] = fields[index].type;
		}
	}

	void CaptureText(
		const char* data,
		const size_t length,
		void* context) noexcept
	{
		static_cast<std::string*>(context)->append(data, length);
	}

	TEST(LoggingTest, NamedTemplateProducesTextAndStructuredFieldsTogether)
	{
		TestLogCategory category{ u8"LogStructuredTest" };
		CapturedLog captured{};
		zen::Logger::SetStructuredSink(&CaptureStructured, &captured);

		zen::Logger::LogMessage(
			category,
			zen::LogLevel::Info,
			u8"Loaded {Asset} in {Milliseconds:.2f} ms",
			u8"Hero.mesh",
			1.5);
		zen::Logger::SetStructuredSink(nullptr);
		zen::Logger::Flush();

		EXPECT_EQ(
			captured.message,
			zen::Utf8StringView{ u8"Loaded Hero.mesh in 1.50 ms" });
		ASSERT_EQ(captured.fieldCount, 2u);
		EXPECT_EQ(captured.names[0], zen::Utf8StringView{ u8"Asset" });
		EXPECT_EQ(captured.values[0], zen::Utf8StringView{ u8"Hero.mesh" });
		EXPECT_EQ(captured.names[1], zen::Utf8StringView{ u8"Milliseconds" });
		EXPECT_EQ(captured.values[1], zen::Utf8StringView{ u8"1.50" });
		EXPECT_EQ(captured.types[1], zen::FormatValueType::FloatingPoint);
	}

	TEST(LoggingTest, ExternalSinkReceivesNamedAndLegacyMessages)
	{
		TestLogCategory category{ u8"LogSinkTest" };
		std::string output{};
		zen::Logger::SetExternalSink(&CaptureText, &output);

		zen::Logger::LogMessage(
			category,
			zen::LogLevel::Info,
			u8"asset={Asset}",
			u8"Hero.mesh");
		zen::Logger::LogMessage(
			category,
			zen::LogLevel::Debug,
			"legacy=%d",
			42);
		zen::Logger::LogMessage(
			category,
			zen::LogLevel::Trace,
			u8"detail");
		zen::Logger::LogMessage(
			category,
			zen::LogLevel::Warning,
			"");
		zen::Logger::Flush();
		zen::Logger::SetExternalSink(nullptr);

		EXPECT_NE(output.find("[LogSinkTest][Info] asset=Hero.mesh"), std::string::npos);
		EXPECT_NE(output.find("[LogSinkTest][Debug] legacy=42"), std::string::npos);
		EXPECT_NE(output.find("[LogSinkTest][Trace] detail"), std::string::npos);
	}

	TEST(LoggingTest, SuppressedMacroDoesNotEvaluateArguments)
	{
		TestLogCategory category{ u8"LogSuppressionTest" };
		category.SetFilter(zen::LogLevelFilter::NoLogging);
		int evaluations{ 0 };

		ZEN_LOG(category, Debug, u8"value={Value}", ++evaluations);

		EXPECT_EQ(evaluations, 0);
		EXPECT_TRUE(category.IsSuppressed(zen::LogLevel::Debug));
	}
}
