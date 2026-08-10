#include <cstddef>
#include <cstdint>
#include <ZnCore/Misc/Guid.h>
#include <gtest/gtest.h>

#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Engine.products.generated.h>

#include <cstring>
#include <optional>
#include <vector>

// AssetSystemV2 N5: MaterialProduct blob の golden fixture(言語境界の交換契約)。
// バイト列は C# 側テスト(ZenEditor.Tests/MaterialProductGoldenTests.cs)の GoldenHex と同一で、
// 生成 MaterialProductWriter の実出力。割れたらレイアウト変更 = ProductVersion も変わっているはず
// (変わらず割れたら writer/view どちらかのバグ)。
namespace
{
	using namespace zen;

	constexpr char kGoldenHex[] =
		"505A5242FFFDB494380000001D01000048000000080000000000000001000000020000005000000002000000D000000002000000010000000000803E0300000004000000050000004341464542414245180000000000000044443333222211118888777766665555AAAA000000000000BBBB000000000000C00000000600000001000000000000001C0000000000000001000000000000000200000000000000CCCC000000000000DDDD000000000000C6000000060000000300000000000000416C6265646F4E6F726D616C000000000807060504030201100F0E0D0C0B0A09100100000900000000000000010000001817161514131211201F1E1D1C1B1A1919010000040000000400000003000000526F7567686E65737354696E74";

	/** golden hex → 整列保証つき所有 blob(ProductView の前提を満たす唯一の作り方)。 */
	ProductStorage FromHex(const char* hex)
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
		return ProductStorage::Copy(Span<const std::byte>{ bytes.data(), bytes.size() });
	}

	/** root 内の u32 欄を書き換えた blob を作る(破損注入用。offset は root 先頭からの相対)。 */
	ProductStorage WithRootU32(const char* hex, size_t offsetInRoot, uint32_t value)
	{
		ProductStorage storage{ FromHex(hex) };
		std::memcpy(storage.MutableBytes().data() + sizeof(ProductBlobHeader) + offsetInRoot, &value, sizeof(value));
		return storage;
	}

	// MaterialProduct のフィールド offset(HeaderTool が固定。textures = span{offset,count} は末尾)。
	constexpr size_t kTexturesSpanOffsetField{ offsetof(MaterialProduct, textures) };

	TEST(MaterialProductBlobTest, GoldenBlobFromCSharpWriterParses)
	{
		const ProductStorage blob{ FromHex(kGoldenHex) };
		const std::optional<ProductView<MaterialProduct>> view{
			ProductView<MaterialProduct>::Open(blob.Bytes()) };
		ASSERT_TRUE(view.has_value());

		const MaterialProduct& product{ view->Root() };
		EXPECT_EQ(view->TryResolve(product.sourceHash), std::u8string_view{ u8"CAFEBABE" });
		EXPECT_EQ(product.paramBlockChunk, 0u);
		EXPECT_EQ(product.pixelShaderChunk, 1u);
		EXPECT_EQ(product.resolveShaderChunk, 2u);
		EXPECT_EQ(product.blendMode, static_cast<uint8_t>(MaterialBlendMode::Masked));
		EXPECT_FLOAT_EQ(product.opacityMaskClipValue, 0.25f);
		EXPECT_EQ(product.shadowShaderChunk, 3u);
		EXPECT_EQ(product.shadowDistanceShaderChunk, 4u);
		EXPECT_EQ(product.visBufferMaskShaderChunk, 5u);

		const std::optional<Span<const MaterialProductTexture>> textures{ view->TryResolve(product.textures) };
		ASSERT_TRUE(textures.has_value());
		ASSERT_EQ(textures->size(), 2u);
		EXPECT_EQ((*textures)[0].offsetInBlock, 24u);
		EXPECT_EQ((*textures)[0].texture, (Guid{ 0x1111222233334444ull, 0x5555666677778888ull }));
		EXPECT_EQ((*textures)[0].parameterId, (Guid{ 0xAAAAull, 0xBBBBull }));
		EXPECT_EQ(view->TryResolve((*textures)[0].name), std::u8string_view{ u8"Albedo" });
		EXPECT_EQ((*textures)[0].addressOverride, 1u); // per-sample override(1=Wrap)
		EXPECT_EQ((*textures)[1].offsetInBlock, 28u);
		EXPECT_EQ((*textures)[1].texture, (Guid{ 1, 2 }));
		EXPECT_EQ((*textures)[1].parameterId, (Guid{ 0xCCCCull, 0xDDDDull }));
		EXPECT_EQ(view->TryResolve((*textures)[1].name), std::u8string_view{ u8"Normal" });
		EXPECT_EQ((*textures)[1].addressOverride, 3u); // per-sample override(3=Mirror)

		// パラメータ表: 同一性 = parameterId、name は副索引。要素内 ProductStringRef の offset は
		// blob 先頭基準なので、要素が固定幅(32B)のまま可変長の名前を運べる。
		const std::optional<Span<const MaterialProductParameter>> parameters{ view->TryResolve(product.parameters) };
		ASSERT_TRUE(parameters.has_value());
		ASSERT_EQ(parameters->size(), 2u);
		EXPECT_EQ((*parameters)[0].parameterId, (Guid{ 0x0102030405060708ull, 0x090A0B0C0D0E0F10ull }));
		EXPECT_EQ(view->TryResolve((*parameters)[0].name), std::u8string_view{ u8"Roughness" });
		EXPECT_EQ((*parameters)[0].offsetInBlock, 0u);
		EXPECT_EQ((*parameters)[0].componentCount, 1u);
		EXPECT_EQ((*parameters)[1].parameterId, (Guid{ 0x1112131415161718ull, 0x191A1B1C1D1E1F20ull }));
		EXPECT_EQ(view->TryResolve((*parameters)[1].name), std::u8string_view{ u8"Tint" });
		EXPECT_EQ((*parameters)[1].offsetInBlock, 4u);
		EXPECT_EQ((*parameters)[1].componentCount, 3u);
	}

	TEST(MaterialProductBlobTest, VersionMismatchFailsOpen)
	{
		// ProductVersion 不一致 = レイアウトが違う = Open 失敗(migration は存在しない → 再 cook)。
		ProductStorage bumped{ FromHex(kGoldenHex) };
		const uint32_t wrongVersion{ ProductTraits<MaterialProduct>::kVersion ^ 1u };
		std::memcpy(bumped.MutableBytes().data() + 4, &wrongVersion, sizeof(wrongVersion));
		EXPECT_FALSE(ProductView<MaterialProduct>::Open(bumped.Bytes()).has_value());

		// 切り詰め(totalSize 矛盾)も拒否。
		const ProductStorage blob{ FromHex(kGoldenHex) };
		EXPECT_FALSE(ProductView<MaterialProduct>::Open(
			Span<const std::byte>{ blob.Bytes().data(), blob.Bytes().size() - 1 }).has_value());
	}

	TEST(MaterialProductBlobTest, UnalignedBlobFailsOpen)
	{
		// 未整列バッファ(mmap の任意 offset・借用バッファ)からは読まずに落とす。
		// 直読みの前提(reinterpret_cast)が成立しないため、空 view ではなく Open 失敗が正しい。
		const ProductStorage blob{ FromHex(kGoldenHex) };
		std::vector<std::byte> shifted(blob.Size() + 1);
		std::memcpy(shifted.data() + 1, blob.Bytes().data(), blob.Size());
		const Span<const std::byte> unaligned{ shifted.data() + 1, blob.Size() };
		ASSERT_NE(reinterpret_cast<uintptr_t>(unaligned.data()) % kProductAlignment, 0u);
		EXPECT_FALSE(ProductView<MaterialProduct>::Open(unaligned).has_value());
	}

	TEST(MaterialProductBlobTest, CorruptSpanResolvesToNulloptNotEmpty)
	{
		// 破損参照は「空 span」ではなく nullopt(= fail-loud。ロード失敗 → 再 cook)。
		// ① 終端超過
		{
			const ProductStorage blob{ WithRootU32(kGoldenHex, kTexturesSpanOffsetField, 0xFFFFFF00u) };
			const std::optional<ProductView<MaterialProduct>> view{
				ProductView<MaterialProduct>::Open(blob.Bytes()) };
			ASSERT_TRUE(view.has_value());
			EXPECT_FALSE(view->TryResolve(view->Root().textures).has_value());
		}
		// ② tail の手前(header/root 領域)を指す offset
		{
			const ProductStorage blob{ WithRootU32(kGoldenHex, kTexturesSpanOffsetField, 8u) };
			const std::optional<ProductView<MaterialProduct>> view{
				ProductView<MaterialProduct>::Open(blob.Bytes()) };
			ASSERT_TRUE(view.has_value());
			EXPECT_FALSE(view->TryResolve(view->Root().textures).has_value());
		}
		// ③ 要素整列を満たさない offset(MaterialProductTexture は Guid を含む=8B 整列)
		{
			const ProductStorage blob{ WithRootU32(kGoldenHex, kTexturesSpanOffsetField, 0x39u) };
			const std::optional<ProductView<MaterialProduct>> view{
				ProductView<MaterialProduct>::Open(blob.Bytes()) };
			ASSERT_TRUE(view.has_value());
			EXPECT_FALSE(view->TryResolve(view->Root().textures).has_value());
		}
	}

	TEST(MaterialProductBlobTest, ProductStorageMoveKeepsViewValid)
	{
		// Res* が blob を保持したまま move される経路(Add<T>(T&&) 等)で view が無効化されないこと。
		ProductStorage blob{ FromHex(kGoldenHex) };
		const std::byte* before{ blob.Bytes().data() };
		const ProductStorage moved{ std::move(blob) };
		EXPECT_EQ(moved.Bytes().data(), before); // バッファのアドレスは動かない(契約)
		EXPECT_TRUE(ProductView<MaterialProduct>::Open(moved.Bytes()).has_value());
	}
}
