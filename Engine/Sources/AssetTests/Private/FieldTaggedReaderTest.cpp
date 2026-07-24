#include <ZnAsset/FieldTaggedReader.h>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <cstring>
#include <optional>
#include <vector>

// バイト列は C# 側テスト(ZenEditor.Tests/FieldTaggedGoldenTests.cs)の GoldenHex と同一で、
// C# FieldTaggedSerializer(ZTFS v2・名前キー)の実出力。割れたら両側を同時に更新すること。
namespace
{
	using namespace zen;

	constexpr char kGoldenHex[] =
		"5A544653020004426C6F620902DEAD0144050800000000000002C0014604040000C03F04466C6167010101044E6F6465"
		"0705015802010E074E756D62657273080A03020102020103020106035265660A10887766554433221100FFEEDDCCBBAA"
		"99065369676E65640202F501045465787406067A656EE29AA108556E7369676E65640302C803";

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
		EXPECT_TRUE(root->TryGetBool(u8"Flag", flag));
		EXPECT_TRUE(flag);

		int64_t signedValue{ 0 };
		EXPECT_TRUE(root->TryGetInt(u8"Signed", signedValue));
		EXPECT_EQ(signedValue, -123);

		uint64_t unsignedValue{ 0 };
		EXPECT_TRUE(root->TryGetUInt(u8"Unsigned", unsignedValue));
		EXPECT_EQ(unsignedValue, 456u);

		float f{ 0.0f };
		EXPECT_TRUE(root->TryGetFloat(u8"F", f));
		EXPECT_FLOAT_EQ(f, 1.5f);

		double d{ 0.0 };
		EXPECT_TRUE(root->TryGetDouble(u8"D", d));
		EXPECT_DOUBLE_EQ(d, -2.25);

		const FieldTaggedValue* text{ root->Field(u8"Text") };
		ASSERT_NE(text, nullptr);
		EXPECT_EQ(text->AsString(), std::u8string{ u8"zen⚡" });

		// 参照は wire 種別 AssetRef(16B = Low u64 + High u64、little-endian)。
		const FieldTaggedValue* ref{ root->Field(u8"Ref") };
		ASSERT_NE(ref, nullptr);
		uint64_t low{ 0 };
		uint64_t high{ 0 };
		ASSERT_TRUE(ref->TryGetAssetRef(low, high));
		EXPECT_EQ(low, 0x1122334455667788ull);
		EXPECT_EQ(high, 0x99AABBCCDDEEFF00ull);

		const FieldTaggedValue* numbers{ root->Field(u8"Numbers") };
		ASSERT_NE(numbers, nullptr);
		ASSERT_EQ(numbers->Items().size(), 3u);
		EXPECT_EQ(numbers->Items()[0].AsInt(), 1);
		EXPECT_EQ(numbers->Items()[1].AsInt(), -2);
		EXPECT_EQ(numbers->Items()[2].AsInt(), 3);

		const FieldTaggedValue* node{ root->Field(u8"Node") };
		ASSERT_NE(node, nullptr);
		int64_t x{ 0 };
		EXPECT_TRUE(node->TryGetInt(u8"X", x));
		EXPECT_EQ(x, 7);

		const FieldTaggedValue* blob{ root->Field(u8"Blob") };
		ASSERT_NE(blob, nullptr);
		ASSERT_EQ(blob->AsBytes().size(), 2u);
		EXPECT_EQ(std::to_integer<uint8_t>(blob->AsBytes()[0]), 0xDEu);
		EXPECT_EQ(std::to_integer<uint8_t>(blob->AsBytes()[1]), 0xADu);
	}

	TEST(FieldTaggedReaderTest, RejectsBadMagicVersionAndTruncation)
	{
		// magic 不一致(旧 'ZTBS')。
		const std::vector<std::byte> ztbs{ FromHex("5A54425302000000") };
		EXPECT_FALSE(ParseFieldTagged(Span<const std::byte>{ ztbs.data(), ztbs.size() }).has_value());

		// 旧 version(v1)は読まない(読み互換なし・fail-loud)。
		const std::vector<std::byte> v1{ FromHex("5A5446530100") };
		EXPECT_FALSE(ParseFieldTagged(Span<const std::byte>{ v1.data(), v1.size() }).has_value());

		// 途中で切れた payload(field length が残量を超える)は全体を破損として弾く。
		std::vector<std::byte> truncated{ FromHex(kGoldenHex) };
		truncated.resize(truncated.size() - 1);
		EXPECT_FALSE(ParseFieldTagged(Span<const std::byte>{ truncated.data(), truncated.size() }).has_value());
	}

	TEST(FieldTaggedReaderTest, SkipsUnknownWireTypeByLength)
	{
		// [field "A": 未知 wire 200, len 3][field "B": VarIntSigned 5] — 未知は skip して後続が読めること。
		const std::vector<std::byte> payload{ FromHex("5A544653" "0200" "0141C803AABBCC" "014202010A") };
		const std::optional<FieldTaggedValue> root{ ParseFieldTagged(Span<const std::byte>{ payload.data(), payload.size() }) };
		ASSERT_TRUE(root.has_value());
		int64_t value{ 0 };
		EXPECT_TRUE(root->TryGetInt(u8"B", value));
		EXPECT_EQ(value, 5);
	}
}
