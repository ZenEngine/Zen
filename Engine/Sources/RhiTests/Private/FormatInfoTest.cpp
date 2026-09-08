#include <ZnRhi/RhiTypes.h>
#include <gtest/gtest.h>
#include <cstdint>

namespace zen::test
{
	// フォーマット情報表(GetTextureFormatInfo)とアップロードレイアウト計算はデバイス不要の純関数。
	// コンパイル時に固定できる性質は static_assert で、それ以外は通常の期待値で押さえる。

	static_assert(rhi::GetTextureFormatInfo(rhi::TextureFormat::R8G8B8A8_Unorm).bytesPerBlock == 4);
	static_assert(!rhi::GetTextureFormatInfo(rhi::TextureFormat::R8G8B8A8_Unorm).IsCompressed());
	static_assert(rhi::GetTextureFormatInfo(rhi::TextureFormat::Bc7Rgba_Unorm).blockWidth == 4);
	static_assert(rhi::GetTextureFormatInfo(rhi::TextureFormat::Bc7Rgba_Unorm).bytesPerBlock == 16);
	static_assert(rhi::GetTextureFormatInfo(rhi::TextureFormat::Bc1Rgba_Unorm).bytesPerBlock == 8);
	static_assert(rhi::IsBlockCompressedFormat(rhi::TextureFormat::Bc4R_Unorm));
	static_assert(rhi::GetTextureFormatInfo(rhi::TextureFormat::D32_Float).hasDepth);
	static_assert(!rhi::GetTextureFormatInfo(rhi::TextureFormat::D32_Float).hasStencil);
	static_assert(rhi::IsStencilFormat(rhi::TextureFormat::D32_Float_S8_Uint));
	static_assert(rhi::GetTextureFormatInfo(rhi::TextureFormat::D32_Float_S8_Uint).bytesPerBlock == 8);
	static_assert(rhi::GetTextureFormatInfo(rhi::TextureFormat::Undefined).bytesPerBlock == 0);

	// 全フォーマットが表に載っていること(Undefined 以外で bytesPerBlock 0 = 抜け)。
	TEST(RhiFormatInfo, EveryConcreteFormatHasBlockSize)
	{
		for (uint32_t i{ 1 }; i < static_cast<uint32_t>(rhi::TextureFormat::Count); ++i)
		{
			const rhi::TextureFormatInfo info{ rhi::GetTextureFormatInfo(static_cast<rhi::TextureFormat>(i)) };
			EXPECT_GT(info.bytesPerBlock, 0u) << "TextureFormat index " << i;
			EXPECT_GE(info.blockWidth, 1u);
			EXPECT_GE(info.blockHeight, 1u);
		}
	}

	// 深度フォーマットは表の hasDepth で定義される(IsDepthFormat は表の別名)。深度は 3 種のみ。
	TEST(RhiFormatInfo, DepthFormatsAreExactlyTheThreeDepthEntries)
	{
		uint32_t depthCount{ 0 };
		for (uint32_t i{ 0 }; i < static_cast<uint32_t>(rhi::TextureFormat::Count); ++i)
		{
			depthCount += rhi::IsDepthFormat(static_cast<rhi::TextureFormat>(i)) ? 1u : 0u;
		}
		EXPECT_EQ(depthCount, 3u);
		EXPECT_TRUE(rhi::IsDepthFormat(rhi::TextureFormat::D16_Unorm));
		EXPECT_TRUE(rhi::IsDepthFormat(rhi::TextureFormat::D32_Float));
		EXPECT_TRUE(rhi::IsDepthFormat(rhi::TextureFormat::D32_Float_S8_Uint));
		EXPECT_FALSE(rhi::IsDepthFormat(rhi::TextureFormat::R32_Float));
	}

	// mip 寸法: 3D は depth が縮みスライス 1、2D 配列は depth 1 でスライス数が配列長。全域判定はこれに基づく。
	TEST(RhiFormatInfo, MipExtentAndWholeMipCoverage)
	{
		rhi::TextureDesc array{};
		array.width = 16;
		array.height = 8;
		array.depthOrArraySize = 3;
		array.numMipLevels = 3;
		const rhi::TextureMipExtent mip2{ rhi::GetTextureMipExtent(array, 2) };
		EXPECT_EQ(mip2.width, 4u);
		EXPECT_EQ(mip2.height, 2u);
		EXPECT_EQ(mip2.depth, 1u);
		EXPECT_EQ(mip2.arraySize, 3u);
		EXPECT_TRUE(rhi::CoversWholeMip(array, rhi::ResolveTextureCopyRegion(array, rhi::TextureCopyRegion{ .mipLevel = 2 })));
		EXPECT_FALSE(rhi::CoversWholeMip(array, rhi::ResolveTextureCopyRegion(array, rhi::TextureCopyRegion{ .mipLevel = 2, .sliceCount = 1 })));
		EXPECT_FALSE(rhi::CoversWholeMip(array, rhi::ResolveTextureCopyRegion(array, rhi::TextureCopyRegion{ .mipLevel = 2, .x = 1 })));

		rhi::TextureDesc volume{};
		volume.width = 8;
		volume.height = 8;
		volume.depthOrArraySize = 4;
		volume.numMipLevels = 2;
		volume.dimension = rhi::TextureDimension::Texture3D;
		const rhi::TextureMipExtent v1{ rhi::GetTextureMipExtent(volume, 1) };
		EXPECT_EQ(v1.depth, 2u);
		EXPECT_EQ(v1.arraySize, 1u);
	}

	// ブロック行数/行サイズ: BC は 4 ピクセル単位で切り上げる。
	TEST(RhiFormatInfo, BlockRowsRoundUp)
	{
		const rhi::TextureFormatInfo bc7{ rhi::GetTextureFormatInfo(rhi::TextureFormat::Bc7Rgba_Unorm) };
		EXPECT_EQ(bc7.RowSizeInBytes(16), 4u * 16u);
		EXPECT_EQ(bc7.RowSizeInBytes(2), 16u);   // 2px でも 1 ブロック
		EXPECT_EQ(bc7.RowSizeInBytes(5), 2u * 16u);
		EXPECT_EQ(bc7.NumRows(16), 4u);
		EXPECT_EQ(bc7.NumRows(1), 1u);

		const rhi::TextureFormatInfo rgba{ rhi::GetTextureFormatInfo(rhi::TextureFormat::R8G8B8A8_Unorm) };
		EXPECT_EQ(rgba.RowSizeInBytes(7), 28u);
		EXPECT_EQ(rgba.NumRows(7), 7u);
	}

	// アップロードレイアウト: 行ピッチは 256 整列、スライス間隔は 512 整列、総量は末尾スライスをパディングしない。
	TEST(RhiFormatInfo, UploadLayoutAlignment)
	{
		// 4x4 RGBA8: 行 16B → ピッチ 256B、4 行 → 1024B。
		const rhi::TextureUploadLayout single{ rhi::ComputeTextureUploadLayout(rhi::TextureFormat::R8G8B8A8_Unorm, 4, 4) };
		EXPECT_EQ(single.rowSizeInBytes, 16u);
		EXPECT_EQ(single.rowPitchInBytes, 256u);
		EXPECT_EQ(single.numRows, 4u);
		EXPECT_EQ(single.depthPitchInBytes, 1024u);
		EXPECT_EQ(single.slicePitchInBytes, 1024u);
		EXPECT_EQ(single.totalBytes, 1024u);

		// 3 行 × 256 = 768 → スライス間隔は 1024(512 整列)、3 スライスの総量 = 1024*2 + 768。
		const rhi::TextureUploadLayout slices{ rhi::ComputeTextureUploadLayout(rhi::TextureFormat::R8_Unorm, 8, 3, 1, 3) };
		EXPECT_EQ(slices.depthPitchInBytes, 768u);
		EXPECT_EQ(slices.slicePitchInBytes, 1024u);
		EXPECT_EQ(slices.numSlices, 3u);
		EXPECT_EQ(slices.totalBytes, 1024u * 2 + 768u);

		// 3D: 深度 2 枚は depthPitch 間隔で詰まる(512 整列はサブリソース間だけ)。
		const rhi::TextureUploadLayout volume{ rhi::ComputeTextureUploadLayout(rhi::TextureFormat::R8_Unorm, 8, 3, 2) };
		EXPECT_EQ(volume.totalBytes, 768u * 2);
	}

	// TextureCopyRegion の「0 = 残り」解決。
	TEST(RhiFormatInfo, ResolveCopyRegionDefaults)
	{
		rhi::TextureDesc desc{};
		desc.width = 64;
		desc.height = 32;
		desc.depthOrArraySize = 4;
		desc.numMipLevels = 3;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;

		const rhi::ResolvedTextureCopyRegion whole{ rhi::ResolveTextureCopyRegion(desc, rhi::TextureCopyRegion{}) };
		EXPECT_EQ(whole.width, 64u);
		EXPECT_EQ(whole.height, 32u);
		EXPECT_EQ(whole.depth, 1u);
		EXPECT_EQ(whole.firstSlice, 0u);
		EXPECT_EQ(whole.sliceCount, 4u);

		const rhi::ResolvedTextureCopyRegion partial{ rhi::ResolveTextureCopyRegion(desc,
			rhi::TextureCopyRegion{ .mipLevel = 2, .firstSlice = 1, .x = 4, .y = 2 }) };
		EXPECT_EQ(partial.mipLevel, 2u);
		EXPECT_EQ(partial.width, 16u - 4u);
		EXPECT_EQ(partial.height, 8u - 2u);
		EXPECT_EQ(partial.firstSlice, 1u);
		EXPECT_EQ(partial.sliceCount, 3u);

		rhi::TextureDesc volume{};
		volume.width = 8;
		volume.height = 8;
		volume.depthOrArraySize = 8;
		volume.numMipLevels = 2;
		volume.dimension = rhi::TextureDimension::Texture3D;
		const rhi::ResolvedTextureCopyRegion volumeRegion{ rhi::ResolveTextureCopyRegion(volume,
			rhi::TextureCopyRegion{ .mipLevel = 1, .firstSlice = 3, .sliceCount = 2, .z = 1 }) };
		EXPECT_EQ(volumeRegion.sliceCount, 1u); // 3D はスライス概念なし
		EXPECT_EQ(volumeRegion.firstSlice, 0u);
		EXPECT_EQ(volumeRegion.depth, 4u - 1u);
	}
}
