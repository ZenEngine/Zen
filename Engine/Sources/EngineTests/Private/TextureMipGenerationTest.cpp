// テクスチャ mip の世代の契約(Docs/Design/VideoMemoryBudget.md §8.2): mip は CAS(内容アドレス)に置き、資産の世代は
// 自分の mip の blob をピンする(CasPins)。同じパス・同じ形式・同じ大きさで内容だけ変えて再 cook しても、旧世代は旧 mip を、
// 新世代は新 mip を読む。旧世代(またはその読み込み要求)が残る間、旧 blob はピンされる(GC は回収しない)。
#include <gtest/gtest.h>

#include <ZnEngine/Assets/ResTexture.h>
#include <ZnTextureCook/TextureProduct.h>
#include <ZnAsset/AssetFile.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

using namespace zen;

namespace
{
	constexpr uint32_t kLarge{ 256 }; // RGBA8 mip 0 = 256 KB(ロード時はピクセルを読まず、全 mip を後から読む)
	constexpr uint32_t kLargeMips{ 9 };

	/** RGBA8 の mip 連結。mip m の全バイト = fill + m(内容だけ違う世代を作る)。 */
	[[nodiscard]] std::vector<std::byte> MakeChainFilled(const uint8_t fill)
	{
		std::vector<std::byte> pixels{};
		uint32_t size{ kLarge };
		for (uint32_t mip{ 0 }; mip < kLargeMips; ++mip)
		{
			pixels.resize(pixels.size() + static_cast<size_t>(size) * size * 4u, static_cast<std::byte>(fill + mip));
			size = size > 1u ? size / 2u : 1u;
		}
		return pixels;
	}

	[[nodiscard]] bool Cook(const std::u8string& path, const std::vector<std::byte>& chain)
	{
		return WriteTextureProduct(path.c_str(), Guid{ 0x3456, 0x789A }, kLarge, kLarge, kLargeMips, TextureProductFormat::Rgba8Unorm,
			/*srgb*/ false, /*addressMode*/ 0, Span<const std::byte>{ chain.data(), chain.size() });
	}

	/** cooked を読み、ResTexture(1 世代)を作る。 */
	[[nodiscard]] std::unique_ptr<ResTexture> LoadGeneration(const std::u8string& path)
	{
		const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
		if (!header)
		{
			return nullptr;
		}
		ProductStorage payload{};
		if (!ReadAssetPayload(path.c_str(), *header, payload))
		{
			return nullptr;
		}
		ResourceLoadContext context{ std::move(payload), *header, path.c_str() };
		auto texture{ std::make_unique<ResTexture>() };
		if (!texture->LoadProduct(context))
		{
			return nullptr;
		}
		return texture;
	}

	/** mip チャンクの CAS blob(product と同じディレクトリの cas/<先頭 16B の hex>.bin)。 */
	[[nodiscard]] std::filesystem::path CasBlobPath(const std::filesystem::path& productPath, const BulkChunkRef& chunk)
	{
		static constexpr char kHex[]{ "0123456789ABCDEF" };
		std::string name{};
		for (int32_t i{ 0 }; i < 16; ++i)
		{
			const uint8_t b{ static_cast<uint8_t>(chunk.hash[i]) };
			name += kHex[b >> 4];
			name += kHex[b & 0xF];
		}
		return productPath.parent_path() / "cas" / (name + ".bin");
	}

	[[nodiscard]] bool AllBytesEqual(const std::vector<std::byte>& bytes, const std::byte value)
	{
		for (const std::byte b : bytes)
		{
			if (b != value)
			{
				return false;
			}
		}
		return !bytes.empty();
	}

	/** テストごとの空ディレクトリ(cas/ を他のテストと共有しない)。 */
	// 実行ごとに一意なディレクトリ。固定名を remove_all で作り直す形は、直前に書いたファイルを別プロセス(ウイルス対策・
	// インデクサ・並行実行のテスト)が一瞬開いていると消し損ね、次の書き込みが失敗する間欠失敗になっていた。
	[[nodiscard]] std::filesystem::path FreshDirectory(const char* name)
	{
		const std::filesystem::path directory{ std::filesystem::temp_directory_path()
			/ (std::string{ name } + "_" + std::to_string(std::random_device{}())) };
		std::error_code error{};
		std::filesystem::remove_all(directory, error);
		std::filesystem::create_directories(directory, error);
		EXPECT_FALSE(error) << "一時ディレクトリを作れない: " << directory.string() << " (" << error.message() << ")";
		return directory;
	}
}

TEST(TextureMipGeneration, MipsAreStoredAsContentAddressedChunks)
{
	const std::filesystem::path directory{ FreshDirectory("ZenTextureMipCasTest") };
	const std::u8string path{ (directory / "T_Cas.znasset").u8string() };
	ASSERT_TRUE(Cook(path, MakeChainFilled(0x10)));

	const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
	ASSERT_TRUE(header.has_value());
	ASSERT_EQ(header->bulkChunks.size(), kLargeMips);
	for (const BulkChunkRef& chunk : header->bulkChunks)
	{
		EXPECT_EQ(chunk.kind, BulkChunkKind::ContentHash);
		EXPECT_TRUE(std::filesystem::exists(CasBlobPath(std::filesystem::path{ path }, chunk)));
	}
	// 同じ内容の再 cook は同じ blob を指す(write-if-absent = 既存を書き換えない)。
	ASSERT_TRUE(Cook(path, MakeChainFilled(0x10)));
	const std::optional<AssetFileHeader> again{ ReadAssetFileHeader(path.c_str()) };
	ASSERT_TRUE(again.has_value());
	EXPECT_EQ(std::memcmp(again->bulkChunks[0].hash, header->bulkChunks[0].hash, sizeof(BulkChunkRef::hash)), 0);

	std::error_code error{};
	std::filesystem::remove_all(directory, error);
}

// 同じパス・同じ形式・同じ大きさで内容だけ変えて再 cook する。
TEST(TextureMipGeneration, RecookWithSameShapeKeepsOldGenerationReadingOldMips)
{
	const std::filesystem::path directory{ FreshDirectory("ZenTextureRecookGenerationTest") };
	const std::u8string path{ (directory / "T_Recook.znasset").u8string() };
	std::error_code error{};

	// 世代 1(内容 A = 0x10 + mip)
	const std::vector<std::byte> chainA{ MakeChainFilled(0x10) };
	ASSERT_TRUE(Cook(path, chainA));
	std::unique_ptr<ResTexture> generation1{ LoadGeneration(path) };
	ASSERT_NE(generation1, nullptr);
	ASSERT_EQ(generation1->FirstLoadedMip(), kLargeMips); // メタデータだけ
	ASSERT_TRUE(generation1->CanReadMip());
	const BulkChunkRef mip0ChunkA{ generation1->MipChunks()[0] };

	// 世代 2(同じパス・同じ形式・同じ大きさ・内容 B = 0x80 + mip)
	const std::vector<std::byte> chainB{ MakeChainFilled(0x80) };
	ASSERT_EQ(chainA.size(), chainB.size());
	ASSERT_TRUE(Cook(path, chainB));
	std::unique_ptr<ResTexture> generation2{ LoadGeneration(path) };
	ASSERT_NE(generation2, nullptr);
	EXPECT_NE(std::memcmp(generation2->MipChunks()[0].hash, mip0ChunkA.hash, sizeof(mip0ChunkA.hash)), 0)
		<< "内容が違うのに同じ CAS 参照";
	EXPECT_FALSE(generation1->HasSameMipContent(*generation2));

	// 旧世代は旧 mip、新世代は新 mip(どの mip も後から読む)。
	std::vector<std::byte> bytes{};
	ASSERT_TRUE(generation1->ReadMip(0, bytes));
	EXPECT_TRUE(AllBytesEqual(bytes, std::byte{ 0x10 })) << "旧世代が新しい cook の mip 0 を読んだ";
	ASSERT_TRUE(generation2->ReadMip(0, bytes));
	EXPECT_TRUE(AllBytesEqual(bytes, std::byte{ 0x80 }));
	ASSERT_TRUE(generation1->ReadMip(4, bytes));
	EXPECT_TRUE(AllBytesEqual(bytes, std::byte{ 0x14 }));
	ASSERT_TRUE(generation1->ReadMip(kLargeMips - 1, bytes));
	EXPECT_TRUE(AllBytesEqual(bytes, static_cast<std::byte>(0x10 + kLargeMips - 1)));
	ASSERT_TRUE(generation2->ReadMip(kLargeMips - 1, bytes));
	EXPECT_TRUE(AllBytesEqual(bytes, static_cast<std::byte>(0x80 + kLargeMips - 1)));

	// 読み直し(EnsureCpuBulk → AdoptBulk)で別の世代の中身を引き取らない(旧世代の mip は旧世代の blob から読み続ける)。
	generation1->EvictBulk();
	generation1->AdoptBulk(*generation2);
	ASSERT_TRUE(generation1->ReadMip(0, bytes));
	EXPECT_TRUE(AllBytesEqual(bytes, std::byte{ 0x10 })) << "別の世代の中身を引き取った";

	// 旧世代が生きている間: 旧 mip 0 の blob はピンされている(GC が回収しない)。記録はプロセスの記録ファイル 1 本
	// (blob ごとにハンドルを持ち続けない = 記録ファイル以外は削除を拒まれない)。
	const std::filesystem::path blobA{ CasBlobPath(std::filesystem::path{ path }, mip0ChunkA) };
	const std::u8string blobAPath{ blobA.u8string() };
	ASSERT_TRUE(std::filesystem::exists(blobA));
	EXPECT_EQ(CasPins::PinCount(blobAPath), 1u) << "使用中の世代の blob がピンされていない";
	const std::u8string journal{ CasPins::JournalPath(blobAPath) };
	ASSERT_FALSE(journal.empty());
	EXPECT_FALSE(std::filesystem::remove(std::filesystem::path{ journal }, error)) << "生きているプロセスの記録を消せた(GC が生存を判定できない)";

	// 読み込み要求(取り出し口の共有)だけが残る: 世代を破棄してもピンは残り、旧 mip を読める。
	std::shared_ptr<AssetChunkSource> pendingRead{ generation1->MipSources()[0] };
	generation1.reset();
	EXPECT_EQ(CasPins::PinCount(blobAPath), 1u) << "読み込み要求が残っているのにピンが外れた";
	ASSERT_TRUE(pendingRead->Read(bytes));
	EXPECT_TRUE(AllBytesEqual(bytes, std::byte{ 0x10 }));

	// 全て手放すとピンが外れ、記録に「外した」ことが残る(GC は記録の差し引きで判定する)。
	pendingRead.reset();
	EXPECT_EQ(CasPins::PinCount(blobAPath), 0u);
	{
		std::ifstream stream{ std::filesystem::path{ journal } };
		const std::string text{ std::istreambuf_iterator<char>{ stream }, std::istreambuf_iterator<char>{} };
		const std::string name{ blobA.stem().string() };
		EXPECT_NE(text.find("+" + name + "\n"), std::string::npos) << text;
		EXPECT_NE(text.find("-" + name + "\n"), std::string::npos) << text;
	}

	// このディレクトリのピンが 0 になると記録は閉じて消える(一時的な CAS ディレクトリごとにハンドルを溜めない)。
	generation2.reset();
	EXPECT_TRUE(CasPins::JournalPath(blobAPath).empty()) << "ピンが無いのに記録が開いたまま";
	EXPECT_FALSE(std::filesystem::exists(std::filesystem::path{ journal })) << "ピンが無いのに記録が残っている";
	std::filesystem::remove_all(directory, error);
}
