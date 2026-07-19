#include <ZnAsset/FieldTaggedReader.h>
#include <gtest/gtest.h>
#include <cstring>
#include <vector>

// AssetSystemV2 N1: ZTFS golden fixture(言語境界の交換契約)。
// バイト列は C# 側テスト(ZenEditor.Tests/FieldTaggedGoldenTests.cs)の GoldenHex と同一で、
// C# FieldTaggedSerializer の実出力。割れたら両側を同時に更新すること。
namespace
{
	using namespace zen;

	constexpr char kGoldenHex[] =
		"5A544653010001010101020202F501030302C8030404040000C03F05050800000000000002C00606067A656EE29AA107"
		"0910887766554433221100FFEEDDCCBBAA9908080A030201020201030201060907040102010E0A0902DEAD";

	std::vector<std::byte> FromHex(const char* hex)
	{
		const size_t length{ std::strlen(hex) };
		std::vector<std::byte> bytes{};
		bytes.reserve(length / 2);
		auto nibble = [](char c) -> uint8_t
		{
			return c >= 'A' ? static_cast<uint8_t>(c - 'A' + 10) : static_cast<uint8_t>(c - '0');
		};
		for (size_t i = 0; i + 1 < length; i += 2)
		{
			bytes.push_back(static_cast<std::byte>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
		}
		return bytes;
	}

	TEST(FieldTaggedReaderTest, GoldenFixtureFromCSharpParses)
	{
		const std::vector<std::byte> payload{ FromHex(kGoldenHex) };
		const std::optional<FieldTaggedValue> root{ ParseFieldTagged(Span<const std::byte>{ payload.data(), payload.size() }) };
		ASSERT_TRUE(root.has_value());

		bool flag{ false };
		EXPECT_TRUE(root->TryGetBool(1, flag));
		EXPECT_TRUE(flag);

		int64_t signedValue{ 0 };
		EXPECT_TRUE(root->TryGetInt(2, signedValue));
		EXPECT_EQ(signedValue, -123);

		uint64_t unsignedValue{ 0 };
		EXPECT_TRUE(root->TryGetUInt(3, unsignedValue));
		EXPECT_EQ(unsignedValue, 456u);

		float f{ 0.0f };
		EXPECT_TRUE(root->TryGetFloat(4, f));
		EXPECT_FLOAT_EQ(f, 1.5f);

		double d{ 0.0 };
		EXPECT_TRUE(root->TryGetDouble(5, d));
		EXPECT_DOUBLE_EQ(d, -2.25);

		const FieldTaggedValue* text{ root->Field(6) };
		ASSERT_NE(text, nullptr);
		EXPECT_EQ(text->AsString(), std::u8string{ u8"zen⚡" });

		// AssetId adapter: 16B = Low u64 + High u64(little-endian)。
		const FieldTaggedValue* ref{ root->Field(7) };
		ASSERT_NE(ref, nullptr);
		ASSERT_EQ(ref->AsBytes().size(), 16u);
		uint64_t low{ 0 };
		uint64_t high{ 0 };
		std::memcpy(&low, ref->AsBytes().data(), 8);
		std::memcpy(&high, ref->AsBytes().data() + 8, 8);
		EXPECT_EQ(low, 0x1122334455667788ull);
		EXPECT_EQ(high, 0x99AABBCCDDEEFF00ull);

		const FieldTaggedValue* numbers{ root->Field(8) };
		ASSERT_NE(numbers, nullptr);
		ASSERT_EQ(numbers->Items().size(), 3u);
		EXPECT_EQ(numbers->Items()[0].AsInt(), 1);
		EXPECT_EQ(numbers->Items()[1].AsInt(), -2);
		EXPECT_EQ(numbers->Items()[2].AsInt(), 3);

		const FieldTaggedValue* node{ root->Field(9) };
		ASSERT_NE(node, nullptr);
		int64_t x{ 0 };
		EXPECT_TRUE(node->TryGetInt(1, x));
		EXPECT_EQ(x, 7);

		const FieldTaggedValue* blob{ root->Field(10) };
		ASSERT_NE(blob, nullptr);
		ASSERT_EQ(blob->AsBytes().size(), 2u);
		EXPECT_EQ(std::to_integer<uint8_t>(blob->AsBytes()[0]), 0xDEu);
		EXPECT_EQ(std::to_integer<uint8_t>(blob->AsBytes()[1]), 0xADu);
	}

	TEST(FieldTaggedReaderTest, RejectsBadMagicAndTruncation)
	{
		// magic 不一致。
		const std::vector<std::byte> ztbs{ FromHex("5A54425302000000") };
		EXPECT_FALSE(ParseFieldTagged(Span<const std::byte>{ ztbs.data(), ztbs.size() }).has_value());

		// 途中で切れた payload(field length が残量を超える)は全体を破損として弾く。
		std::vector<std::byte> truncated{ FromHex(kGoldenHex) };
		truncated.resize(truncated.size() - 1);
		EXPECT_FALSE(ParseFieldTagged(Span<const std::byte>{ truncated.data(), truncated.size() }).has_value());
	}

	TEST(FieldTaggedReaderTest, SkipsUnknownWireTypeByLength)
	{
		// [field 1: 未知 wire 200, len 3][field 2: VarIntSigned 5] — 未知は skip して後続が読めること。
		const std::vector<std::byte> payload{ FromHex("5A544653" "0100" "01C803AABBCC" "0202010A") };
		const std::optional<FieldTaggedValue> root{ ParseFieldTagged(Span<const std::byte>{ payload.data(), payload.size() }) };
		ASSERT_TRUE(root.has_value());
		int64_t value{ 0 };
		EXPECT_TRUE(root->TryGetInt(2, value));
		EXPECT_EQ(value, 5);
	}
}
