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

	// C# 側テスト(ZenEditor.Tests/FieldTaggedMathTypesTests.cs)の GoldenHex と同一。
	constexpr char kMathGoldenHex[] =
		"5A54465302000249640F10112233445566778899AABBCCDDEEFF0004526762610E04FF80402003526F740D10000000000"
		"0000000F404353FF404353F0454696E740D100000803F0000003F0000803E0000803F0256320B080000803F000000C002"
		"56330C0C0000003F0000C03F000040C00256340D100000803F000000400000404000008040";

	TEST(FieldTaggedReaderTest, MathGoldenFixtureFromCSharpParses)
	{
		const std::vector<std::byte> payload{ FromHex(kMathGoldenHex) };
		const std::optional<FieldTaggedValue> root{ ParseFieldTagged(Span<const std::byte>{ payload.data(), payload.size() }) };
		ASSERT_TRUE(root.has_value());

		const FieldTaggedValue* v2{ root->Field(u8"V2") };
		ASSERT_NE(v2, nullptr);
		float f2[2]{};
		ASSERT_TRUE(v2->TryGetFloats(f2, 2));
		EXPECT_FLOAT_EQ(f2[0], 1.0f);
		EXPECT_FLOAT_EQ(f2[1], -2.0f);

		const FieldTaggedValue* v3{ root->Field(u8"V3") };
		ASSERT_NE(v3, nullptr);
		float f3[3]{};
		ASSERT_TRUE(v3->TryGetFloats(f3, 3));
		EXPECT_FLOAT_EQ(f3[0], 0.5f);
		EXPECT_FLOAT_EQ(f3[1], 1.5f);
		EXPECT_FLOAT_EQ(f3[2], -3.0f);
		EXPECT_FALSE(v3->TryGetFloats(f2, 2)); // 要素数不一致は false

		const FieldTaggedValue* v4{ root->Field(u8"V4") };
		ASSERT_NE(v4, nullptr);
		float f4[4]{};
		ASSERT_TRUE(v4->TryGetFloats(f4, 4));
		EXPECT_FLOAT_EQ(f4[0], 1.0f);
		EXPECT_FLOAT_EQ(f4[3], 4.0f);

		const FieldTaggedValue* rot{ root->Field(u8"Rot") };
		ASSERT_NE(rot, nullptr);
		ASSERT_TRUE(rot->TryGetFloats(f4, 4));
		EXPECT_FLOAT_EQ(f4[2], 0.7071068f);
		EXPECT_FLOAT_EQ(f4[3], 0.7071068f);

		const FieldTaggedValue* tint{ root->Field(u8"Tint") };
		ASSERT_NE(tint, nullptr);
		ASSERT_TRUE(tint->TryGetFloats(f4, 4));
		EXPECT_FLOAT_EQ(f4[0], 1.0f);
		EXPECT_FLOAT_EQ(f4[1], 0.5f);
		EXPECT_FLOAT_EQ(f4[2], 0.25f);
		EXPECT_FLOAT_EQ(f4[3], 1.0f);

		const FieldTaggedValue* rgba{ root->Field(u8"Rgba") };
		ASSERT_NE(rgba, nullptr);
		uint8_t r{}, g{}, b{}, a{};
		ASSERT_TRUE(rgba->TryGetColor32(r, g, b, a));
		EXPECT_EQ(r, 255u);
		EXPECT_EQ(g, 128u);
		EXPECT_EQ(b, 64u);
		EXPECT_EQ(a, 32u);

		const FieldTaggedValue* id{ root->Field(u8"Id") };
		ASSERT_NE(id, nullptr);
		std::byte guid[16]{};
		ASSERT_TRUE(id->TryGetGuidBytes(guid));
		EXPECT_EQ(std::to_integer<uint8_t>(guid[0]), 0x11u);  // RFC 4122 big-endian 先頭
		EXPECT_EQ(std::to_integer<uint8_t>(guid[15]), 0x00u);
	}

	TEST(FieldTaggedReaderTest, MathWireSizeMismatchIsCorruption)
	{
		// Float3 なのに 8B — サイズ固定 wire の不一致は全体破損として弾く。
		const std::vector<std::byte> bad{ FromHex("5A544653" "0200" "0158" "0C" "08" "0000803F000000C0") };
		EXPECT_FALSE(ParseFieldTagged(Span<const std::byte>{ bad.data(), bad.size() }).has_value());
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

	// C# ReadFieldStrict と対称の厳格読み(同じバイト列で言語により判定が変わらないこと)。

	TEST(FieldTaggedReaderTest, RejectsDuplicateFieldName)
	{
		// [field "A": VarIntSigned 1][field "A": VarIntSigned 2] — 同名重複は破損。
		const std::vector<std::byte> payload{ FromHex("5A544653" "0200" "0141020102" "0141020104") };
		EXPECT_FALSE(ParseFieldTagged(Span<const std::byte>{ payload.data(), payload.size() }).has_value());
	}

	TEST(FieldTaggedReaderTest, RejectsInvalidUtf8FieldName)
	{
		// 名前 = 0xFF(不正 UTF-8 先頭バイト)。
		const std::vector<std::byte> payload{ FromHex("5A544653" "0200" "01FF020102") };
		EXPECT_FALSE(ParseFieldTagged(Span<const std::byte>{ payload.data(), payload.size() }).has_value());

		// 名前 = 0xC0 0x80(overlong NUL)。
		const std::vector<std::byte> overlong{ FromHex("5A544653" "0200" "02C080020102") };
		EXPECT_FALSE(ParseFieldTagged(Span<const std::byte>{ overlong.data(), overlong.size() }).has_value());
	}

	std::optional<FieldTaggedValue> ParseHex(const char* hex)
	{
		const std::vector<std::byte> bytes{ FromHex(hex) };
		return ParseFieldTagged(Span<const std::byte>{ bytes.data(), bytes.size() });
	}

	TEST(FieldTaggedReaderTest, VarIntBoundariesMatchCSharp)
	{
		// C# ZtfsReader.ReadVarULong / ReadVarInt32(+ 呼び出し側の「負なら不正」)と同じ判定。フィールド = 名前 "A" /
		// wire 3(VarIntUnsigned)/ 値の長さ / 値。
		// 64bit: 10 バイトで UINT64_MAX は有効。10 バイト目が 1 を超える(あふれるビットがある)なら拒否(黙って捨てない)。
		const std::optional<FieldTaggedValue> max{ ParseHex("5A544653" "0200" "014103" "0A" "FFFFFFFFFFFFFFFFFF01") };
		ASSERT_TRUE(max.has_value());
		uint64_t value{};
		ASSERT_TRUE(max->TryGetUInt(u8"A", value));
		EXPECT_EQ(value, UINT64_MAX);
		EXPECT_FALSE(ParseHex("5A544653" "0200" "014103" "0A" "80808080808080808002").has_value());

		// 長さ(32bit): 5 バイトまで。5 バイトで表した小さい値は有効、6 バイトは拒否、0x80000000 以上(C# では負)は拒否。
		EXPECT_TRUE(ParseHex("5A544653" "0200" "8180808000" "41" "03" "01" "07").has_value());
		EXPECT_FALSE(ParseHex("5A544653" "0200" "818080808000" "41" "03" "01" "07").has_value());
		EXPECT_FALSE(ParseHex("5A544653" "0200" "014103" "8080808008" "07").has_value());
	}
}
