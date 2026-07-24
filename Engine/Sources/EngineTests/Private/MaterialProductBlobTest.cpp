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
		"505A5242CD4A3B4F1C000000680000002C0000000800000000000000010000000200000038000000020000004341464542414245000000001800000000000000444433332222111188887777666655551C0000000000000001000000000000000200000000000000";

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

	TEST(MaterialProductBlobTest, GoldenBlobFromCSharpWriterParses)
	{
		const std::vector<std::byte> blob{ FromHex(kGoldenHex) };
		const std::optional<ProductBlobView> view{ ProductBlobView::Open<MaterialProduct>(
			Span<const std::byte>{ blob.data(), blob.size() }, ProductTraits<MaterialProduct>::kVersion) };
		ASSERT_TRUE(view.has_value());

		const MaterialProduct& product{ view->Root<MaterialProduct>() };
		EXPECT_EQ(view->Resolve(product.sourceHash), std::u8string_view{ u8"CAFEBABE" });
		EXPECT_EQ(product.paramBlockChunk, 0u);
		EXPECT_EQ(product.pixelShaderChunk, 1u);
		EXPECT_EQ(product.resolveShaderChunk, 2u);

		const Span<const MaterialProductTexture> textures{ view->Resolve(product.textures) };
		ASSERT_EQ(textures.size(), 2u);
		EXPECT_EQ(textures[0].offsetInBlock, 24u);
		EXPECT_EQ(textures[0].texture, (Guid{ 0x1111222233334444ull, 0x5555666677778888ull }));
		EXPECT_EQ(textures[1].offsetInBlock, 28u);
		EXPECT_EQ(textures[1].texture, (Guid{ 1, 2 }));
	}

	TEST(MaterialProductBlobTest, VersionMismatchFailsOpen)
	{
		// ProductVersion 不一致 = レイアウトが違う = Open 失敗(migration は存在しない → 再 cook)。
		const std::vector<std::byte> blob{ FromHex(kGoldenHex) };
		EXPECT_FALSE(ProductBlobView::Open<MaterialProduct>(
			Span<const std::byte>{ blob.data(), blob.size() },
			ProductTraits<MaterialProduct>::kVersion ^ 1u).has_value());

		// 切り詰め(totalSize 矛盾)も拒否。
		std::vector<std::byte> truncated{ blob };
		truncated.resize(truncated.size() - 1);
		EXPECT_FALSE(ProductBlobView::Open<MaterialProduct>(
			Span<const std::byte>{ truncated.data(), truncated.size() },
			ProductTraits<MaterialProduct>::kVersion).has_value());
	}
}
