#include <ZnCore/Containers/String.h>
#include <gtest/gtest.h>

#include <ZnCore/Strings/Format.h>

namespace
{
	TEST(FormatTest, FormatsUtf8NamedFieldsAndPreservesTheirTypes)
	{
		const auto result{ zen::FormatStructured(
			u8"Texture {Format}: {Width}x{Height}, ready={Ready}",
			u8"RGBA8",
			1920u,
			1080u,
			true) };

		EXPECT_EQ(
			result.ToView(),
			zen::Utf8StringView{ u8"Texture RGBA8: 1920x1080, ready=true" });
		ASSERT_EQ(result.FieldCount(), 4u);

		const zen::FormatFieldView format{ result.GetField(0) };
		EXPECT_EQ(format.name, zen::Utf8StringView{ u8"Format" });
		EXPECT_EQ(format.value, zen::Utf8StringView{ u8"RGBA8" });
		EXPECT_EQ(format.type, zen::FormatValueType::String);

		const zen::FormatFieldView width{ result.GetField(1) };
		EXPECT_EQ(width.name, zen::Utf8StringView{ u8"Width" });
		EXPECT_EQ(width.value, zen::Utf8StringView{ u8"1920" });
		EXPECT_EQ(width.type, zen::FormatValueType::UnsignedInteger);

		const zen::FormatFieldView ready{ result.GetField(3) };
		EXPECT_EQ(ready.name, zen::Utf8StringView{ u8"Ready" });
		EXPECT_EQ(ready.value, zen::Utf8StringView{ u8"true" });
		EXPECT_EQ(ready.type, zen::FormatValueType::Boolean);
	}

	TEST(FormatTest, SupportsEscapesWidthHexAndFloatingPointPrecision)
	{
		const zen::Utf8String result{
			zen::Format(u8"{{id}}=0x{Id:08X}, time={Time:.3f}", 0x2Au, 1.25) };

		EXPECT_EQ(
			result,
			zen::Utf8StringView{ u8"{id}=0x0000002A, time=1.250" });
	}

	TEST(FormatTest, FixedBufferReportsTruncation)
	{
		const auto result{
			zen::FormatStructured<8, 2>(u8"{Value}", u8"0123456789") };

		EXPECT_TRUE(result.WasTruncated());
		EXPECT_EQ(result.ToView(), zen::Utf8StringView{ u8"01234567" });
		ASSERT_EQ(result.FieldCount(), 1u);
		EXPECT_EQ(result.GetField(0).value, zen::Utf8StringView{ u8"01234567" });
	}

	TEST(FormatTest, FieldCapacityTruncatesMetadataWithoutLosingText)
	{
		const auto result{
			zen::FormatStructured<64, 1>(u8"{First}/{Second}", 10, 20) };

		EXPECT_TRUE(result.WasTruncated());
		EXPECT_EQ(result.ToView(), zen::Utf8StringView{ u8"10/20" });
		ASSERT_EQ(result.FieldCount(), 1u);
		EXPECT_EQ(result.GetField(0).name, zen::Utf8StringView{ u8"First" });
		EXPECT_EQ(result.GetField(0).value, zen::Utf8StringView{ u8"10" });
	}
}
