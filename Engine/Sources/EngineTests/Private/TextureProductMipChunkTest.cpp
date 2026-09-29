// テクスチャ product の mip ごとのチャンク(Docs/Design/VideoMemoryBudget.md §8): cook はチャンク i = mip i で書き、
// ResTexture はロード時に全 mip を連結しつつ、mip 1 枚だけをディスクから読み直せる(テクスチャストリーミング用)。
#include <gtest/gtest.h>

#include <ZnEngine/Assets/ResTexture.h>
#include <ZnTextureCook/TextureProduct.h>
#include <ZnAsset/AssetFile.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

using namespace zen;

namespace
{
	constexpr uint32_t kSize{ 64 };
	constexpr uint32_t kMips{ 7 }; // 64 → 1

	/** RGBA8 の mip 連結。各 mip の全バイトを mip 番号で埋める(どの mip を読んだか見分ける)。 */
	[[nodiscard]] std::vector<std::byte> MakeChain()
	{
		std::vector<std::byte> pixels{};
		uint32_t size{ kSize };
		for (uint32_t mip{ 0 }; mip < kMips; ++mip)
		{
			pixels.resize(pixels.size() + static_cast<size_t>(size) * size * 4u, static_cast<std::byte>(mip));
			size = size > 1u ? size / 2u : 1u;
		}
		return pixels;
	}

	[[nodiscard]] std::u8string TempPath(const char* name)
	{
		// mip は product と同じディレクトリの cas/ に置かれる = テスト専用のディレクトリへ書く。
		const std::filesystem::path directory{ std::filesystem::temp_directory_path() / "ZenTextureProductMipChunkTest" };
		std::error_code error{};
		std::filesystem::create_directories(directory, error);
		return (directory / name).u8string();
	}
}

TEST(TextureProductMipChunk, WritesOneChunkPerMipAndReadsSingleMipBack)
{
	const std::vector<std::byte> chain{ MakeChain() };
	const std::u8string path{ TempPath("ZenTextureProductMipChunkTest.znasset") };
	const Guid guid{ 0x1234, 0x5678 };
	ASSERT_TRUE(WriteTextureProduct(path.c_str(), guid, kSize, kSize, kMips, TextureProductFormat::Rgba8Unorm,
		/*srgb*/ false, /*addressMode*/ 0, Span<const std::byte>{ chain.data(), chain.size() }));

	const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
	ASSERT_TRUE(header.has_value());
	EXPECT_EQ(header->bulkChunks.size(), kMips) << "mip ごとに 1 チャンクになっていない";

	ProductStorage payload{};
	ASSERT_TRUE(ReadAssetPayload(path.c_str(), *header, payload));
	ResourceLoadContext context{ std::move(payload), *header, path.c_str() };
	ResTexture texture{};
	ASSERT_TRUE(texture.LoadProduct(context));

	// CAS の mip を持つ資産はピクセルを読まない(メタデータだけ。初期常駐は描画側が GPU のタイリングで決めて非同期に読む)。
	EXPECT_EQ(texture.MipCount(), kMips);
	EXPECT_TRUE(texture.Pixels().empty());
	EXPECT_EQ(texture.FirstLoadedMip(), kMips);

	// mip 1 枚ずつ読める(CPU のピクセルを捨てた扱いの後でも。取り出し口があれば常に「読める」)。
	texture.EvictBulk();
	EXPECT_TRUE(texture.HasBulkResident());
	ASSERT_TRUE(texture.CanReadMip());
	EXPECT_EQ(texture.MipChunks().size(), kMips);
	std::vector<std::byte> mip3{};
	ASSERT_TRUE(texture.ReadMip(3, mip3));
	EXPECT_EQ(mip3.size(), static_cast<size_t>(8u * 8u * 4u)); // 64 >> 3 = 8
	for (const std::byte value : mip3)
	{
		ASSERT_EQ(value, std::byte{ 3 });
	}
	std::vector<std::byte> outOfRange{};
	EXPECT_FALSE(texture.ReadMip(kMips, outOfRange));

	std::error_code error{};
	std::filesystem::remove(std::filesystem::path{ path }, error);
}

// 大きいテクスチャもロード時にピクセルを読まない(初回のディスク読み込みと CPU メモリはメタデータだけ)。全 mip を後から読める。
TEST(TextureProductMipChunk, LargeTextureLoadsMetadataOnly)
{
	constexpr uint32_t kLarge{ 256 }; // RGBA8 の mip 0 = 256 KB / mip 1 = 64 KB
	constexpr uint32_t kLargeMips{ 9 };
	std::vector<std::byte> chain{};
	uint32_t size{ kLarge };
	for (uint32_t mip{ 0 }; mip < kLargeMips; ++mip)
	{
		chain.resize(chain.size() + static_cast<size_t>(size) * size * 4u, static_cast<std::byte>(mip));
		size = size > 1u ? size / 2u : 1u;
	}
	const std::u8string path{ TempPath("ZenTextureProductPartialLoadTest.znasset") };
	ASSERT_TRUE(WriteTextureProduct(path.c_str(), Guid{ 0x2345, 0x6789 }, kLarge, kLarge, kLargeMips, TextureProductFormat::Rgba8Unorm,
		false, 0, Span<const std::byte>{ chain.data(), chain.size() }));

	const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
	ASSERT_TRUE(header.has_value());
	ProductStorage payload{};
	ASSERT_TRUE(ReadAssetPayload(path.c_str(), *header, payload));
	ResourceLoadContext context{ std::move(payload), *header, path.c_str() };
	ResTexture texture{};
	ASSERT_TRUE(texture.LoadProduct(context));

	EXPECT_EQ(texture.MipCount(), kLargeMips);
	EXPECT_EQ(texture.FirstLoadedMip(), kLargeMips) << "ロード時にピクセルを読んだ";
	EXPECT_TRUE(texture.Pixels().empty());
	const size_t mip0Bytes{ static_cast<size_t>(kLarge) * kLarge * 4u };
	std::vector<std::byte> tail{};
	ASSERT_TRUE(texture.ReadMip(kLargeMips - 1, tail));
	EXPECT_EQ(tail.size(), 4u);
	EXPECT_EQ(tail[0], static_cast<std::byte>(kLargeMips - 1));
	std::vector<std::byte> mip0{};
	ASSERT_TRUE(texture.ReadMip(0, mip0));
	EXPECT_EQ(mip0.size(), mip0Bytes);
	EXPECT_EQ(mip0.back(), std::byte{ 0 });

	std::error_code error{};
	std::filesystem::remove(std::filesystem::path{ path }, error);
}

// 手続き生成(FromPixels)はファイルを持たない = mip の読み直しはできない(ストリーマは CPU の全 mip を使う)。
TEST(TextureProductMipChunk, FromPixelsCannotReadMip)
{
	const std::vector<std::byte> pixels(4u * 4u * 4u, std::byte{ 0x7F });
	const ResTexture texture{ ResTexture::FromPixels(4, 4, rhi::TextureFormat::R8G8B8A8_Unorm,
		Span<const std::byte>{ pixels.data(), pixels.size() }, Guid{ 1, 2 }) };
	EXPECT_FALSE(texture.CanReadMip());
}
