#include <ZnAsset/AssetFile.h>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <system_error>
#include <vector>
#include <ZenTesting/TempDirectory.h>

// AssetSystemV2 N2: ZNAS v2 envelope golden fixture(言語境界の交換契約)。
// バイト列は C# 側テスト(ZenEditor.Tests/AssetFileGoldenTests.cs)の GoldenHex と同一で、
// C# AssetFile.ToBytes の実出力。割れたら両側の実装と fixture を同時に更新すること。
namespace
{
	using namespace zen;

	constexpr char kGoldenHex[] =
		"5A4E4153020000000200000010010000887766554433221100FFEEDDCCBBAA99AB0000000700000000000000000000000000000000000000000000000000000000000000000000005C9A86EFEE74B60E868E25970148F23301000000000000000000000000000000050000005A5348310700000000000000100100000000000030000000000000003000000000000000080000000000000040010000000000002000000000000000200000000000000009000000000000006001000000000000060000000000000006000000000000000A0000000000000066010000000000000800000000000000080000000000000005000000000000006E010000000000000300000000000000030000000000000001000000000000000200000000000000770000000000000003000000000000000400000000000000000000000100000000000000AB0000000000000000000000000000000000000003000000000000005A5446530100C500000009000000AABBCC";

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

	TEST(AssetFileV2GoldenTest, GoldenEnvelopeFromCSharpParses)
	{
		const std::vector<std::byte> bytes{ FromHex(kGoldenHex) };
		const zen::test::TempDirectory scratch{ "zen-envelope-v2-golden" };
		const std::filesystem::path path{
			scratch / "zen-envelope-v2-golden.znasset" };
		{
			std::FILE* file{};
			ASSERT_EQ(fopen_s(&file, path.string().c_str(), "wb"), 0);
			ASSERT_EQ(std::fwrite(bytes.data(), 1, bytes.size(), file), bytes.size());
			std::fclose(file);
		}

		const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.u8string().c_str()) };
		std::error_code ec{};
		ASSERT_TRUE(header.has_value());

		EXPECT_TRUE(header->isProduct);
		EXPECT_EQ(header->assetTypeId, AssetTypeId{ 0xABu });
		EXPECT_EQ(header->schemaVersion, 7u);

		// ImportMap: Hard(expectedType 0x77)+ Soft の 2 行。
		ASSERT_EQ(header->imports.size(), 2u);
		EXPECT_EQ(header->imports[0].expectedTypeId, AssetTypeId{ 0x77u });
		EXPECT_EQ(header->imports[0].kind, AssetRefKind::Hard);
		EXPECT_EQ(header->imports[1].kind, AssetRefKind::Soft);

		// Hard fan-out 抽出は Soft を除く。
		EXPECT_EQ(header->HardImportGuids().size(), 1u);

		ASSERT_EQ(header->exports.size(), 1u);
		EXPECT_EQ(header->exports[0].subId, 0u);
		EXPECT_EQ(header->exports[0].typeId, AssetTypeId{ 0xABu });
		EXPECT_EQ(header->exports[0].dataSize, 3u);

		ASSERT_EQ(header->customVersions.size(), 1u);
		EXPECT_EQ(header->customVersions[0].systemId, 0xC5u);
		EXPECT_EQ(header->customVersions[0].version, 9u);

		ASSERT_EQ(header->registryMeta.size(), 6u); // 空 ZTFS('ZTFS'+version)
		EXPECT_EQ(std::to_integer<uint8_t>(header->registryMeta[0]), 0x5Au);

		std::vector<std::byte> payload{};
		ASSERT_TRUE(ReadAssetPayload(path.u8string().c_str(), *header, payload));
		ASSERT_EQ(payload.size(), 3u);
		EXPECT_EQ(std::to_integer<uint8_t>(payload[0]), 0xAAu);
		EXPECT_EQ(std::to_integer<uint8_t>(payload[2]), 0xCCu);

		std::filesystem::remove(path, ec);
	}

	TEST(AssetFileV2GoldenTest, CppWriteReadRoundtrip)
	{
		AssetFileHeader header{};
		header.assetGuid = Guid{ 0x1122334455667788ull, 0x99AABBCCDDEEFF00ull };
		header.assetTypeId = AssetTypeId{ 0xAB };
		header.schemaVersion = 7;
		header.isProduct = true;
		header.imports.push_back(AssetImportRow{ .guid = Guid{ 1, 2 }, .expectedTypeId = AssetTypeId{ 0x77 }, .kind = AssetRefKind::Hard });
		header.imports.push_back(AssetImportRow{ .guid = Guid{ 3, 4 }, .kind = AssetRefKind::Soft });
		header.exports.push_back(AssetExportRow{ .subId = 0, .typeId = AssetTypeId{ 0xAB }, .dataSize = 3 });
		header.customVersions.push_back(AssetCustomVersionRow{ 0xC5, 9 });
		header.registryMeta = FromHex("5A5446530100");

		const zen::test::TempDirectory scratch{ "zen-envelope-v2-roundtrip" };
		const std::filesystem::path path{
			scratch / "zen-envelope-v2-roundtrip.znasset" };
		const std::byte payload[3]{ std::byte{ 0xAA }, std::byte{ 0xBB }, std::byte{ 0xCC } };
		ASSERT_TRUE(SaveAssetFile(path.u8string().c_str(), header,
			Span<const std::byte>{ payload, 3 }));

		// C# と同じヘッダ・payload → ファイル全体が golden(C# の出力)とバイト一致する。ソース内容ハッシュ
		// (payloadHash[0..16)+種別・reserved の印 "ZSH1"。AssetSystemV2.md §6)も両言語で同じ値になることをここで固定する。
		{
			std::FILE* file{};
			ASSERT_EQ(fopen_s(&file, path.string().c_str(), "rb"), 0);
			std::vector<std::byte> written(4096);
			const size_t got{ std::fread(written.data(), 1, written.size(), file) };
			std::fclose(file);
			written.resize(got);
			EXPECT_EQ(written, FromHex(kGoldenHex));
		}

		const std::optional<AssetFileHeader> read{ ReadAssetFileHeader(path.u8string().c_str()) };
		ASSERT_TRUE(read.has_value());
		EXPECT_TRUE(read->isProduct);
		ASSERT_EQ(read->imports.size(), 2u);
		EXPECT_EQ(read->imports[0].expectedTypeId, AssetTypeId{ 0x77u });
		EXPECT_EQ(read->imports[1].kind, AssetRefKind::Soft);
		ASSERT_EQ(read->exports.size(), 1u);
		EXPECT_EQ(read->exports[0].dataSize, 3u);
		ASSERT_EQ(read->customVersions.size(), 1u);
		EXPECT_EQ(read->registryMeta.size(), 6u);

		std::error_code ec{};
		std::filesystem::remove(path, ec);
	}
}
