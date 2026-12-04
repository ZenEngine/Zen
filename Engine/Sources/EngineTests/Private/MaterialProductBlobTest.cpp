#include <cstddef>
#include <cstdint>
#include <ZnCore/Misc/Guid.h>
#include <gtest/gtest.h>

#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Engine.products.generated.h>

#include <ZnAsset/AssetFile.h> // ReadAssetBulkChunk(CAS 参照の読み手テスト)

#include <cstring>
#include <filesystem>
#include <fstream>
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
		"505A52422237E4939800000020020000A800000008000000000000000100000002000000B0000000020000004001000002000000010000000000803E0300000004000000050000000600000007000000000000000800000090010000000000009001000003000000000000000000000000000000000000002002000000000000200200000000000000000000000000000000000000000000000000000900000025000000000000004341464542414245180000000000000044443333222211118888777766665555AAAA000000000000BBBB0000000000003001000006000000010002020000000000000000000000001C0000000000000001000000000000000200000000000000CCCC000000000000DDDD000000000000360100000600000003020000000000000000000000000000416C6265646F4E6F726D616C000000000807060504030201100F0E0D0C0B0A09800100000900000000000000010000001817161514131211201F1E1D1C1B1A1989010000040000000400000003000000526F7567686E65737354696E7400000001000000000000001817161514131211201F1E1D1C1B1A19000300000000003F0000003F0000003F0000000000000000010003000000000000000000000000000000000000000000000000000000803F0000803F0000803F000000000000000000FF00000000000000000000000000000000000000000000000000000000803F0000803F0000803F0000000000000000";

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

	// flags の位置とビットの意味は C# の cook(MaterialBake: bit0 = TwoSided / bit1 = UsesSubsurface)と、
	// C# テスト(MaterialCookerTests.Cook_WritesProductFlags_TwoSidedAndUsesSubsurface が root+64 を直読み)との交換契約。
	TEST(MaterialProductBlobTest, FlagBitsMatchCookWriter)
	{
		EXPECT_EQ(offsetof(MaterialProduct, flags), 64u);
		EXPECT_EQ(kMaterialProductFlagTwoSided, 0x1);
		EXPECT_EQ(kMaterialProductFlagUsesSubsurface, 0x2);
		EXPECT_EQ(kMaterialProductFlagResolveSrgbBaseColor, 0x4);
		EXPECT_EQ(kMaterialProductFlagTranslucencyAfterDof, 0x8); // C# MaterialBake の bit3(Composite After DOF)
		EXPECT_EQ(kMaterialProductFlagTwoSided & kMaterialProductFlagUsesSubsurface, 0) << "ビットが重ならない";
		EXPECT_EQ((kMaterialProductFlagTwoSided | kMaterialProductFlagUsesSubsurface) & kMaterialProductFlagResolveSrgbBaseColor, 0) << "ビットが重ならない";
		EXPECT_EQ((kMaterialProductFlagTwoSided | kMaterialProductFlagUsesSubsurface | kMaterialProductFlagResolveSrgbBaseColor)
			& kMaterialProductFlagTranslucencyAfterDof, 0) << "ビットが重ならない";
	}

	// サブサーフェスのプロファイルの欄(SubsurfaceScattering.md §8.1)。書き手が設定しない product(この golden・マテリアル
	// インスタンス)は「参照なし・欄なし」として読めること。位置は +1 で持つ(0 = 欄なし)ので、C# の生成 Writer の既定 0 が
	// 「ブロックの先頭に欄がある」にならない。
	TEST(MaterialProductBlobTest, SubsurfaceProfileFieldsDefaultToNone)
	{
		const MaterialProduct defaults{};
		EXPECT_FALSE(defaults.subsurfaceProfile.IsValid());
		EXPECT_EQ(defaults.subsurfaceProfileOffsetPlusOne, 0u);

		const ProductStorage blob{ FromHex(kGoldenHex) };
		const std::optional<ProductView<MaterialProduct>> view{ ProductView<MaterialProduct>::Open(blob.Bytes()) };
		ASSERT_TRUE(view.has_value());
		EXPECT_FALSE(view->Root().subsurfaceProfile.IsValid());
		EXPECT_EQ(view->Root().subsurfaceProfileOffsetPlusOne, 0u);
	}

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
		EXPECT_EQ(product.vertexShaderChunk, 6u); // WPO の生成 VS(fixture では存在扱い)
		EXPECT_EQ(product.forwardShaderChunk, 7u); // 半透明 forward PS(fixture では存在扱い)
		EXPECT_EQ(product.surfaceBakeShaderChunk, 9u); // RT のヒット面の焼き CS(RtSurfaceBake.md)
		EXPECT_EQ(product.surfaceContextReads, 0x25u); // Time | WorldPosition | Uv0(kMaterialSurfaceRead*)
		EXPECT_EQ(product.particleShaderChunk, 8u); // エフェクトの粒用 PS(fixture では存在扱い)
		// Material Parameter Collection 参照表(Field 16。fixture では空 = 参照なし。span は空で解決できる)。
		const std::optional<Span<const MaterialProductCollectionRef>> collections{ view->TryResolve(product.collections) };
		ASSERT_TRUE(collections.has_value());
		EXPECT_TRUE(collections->empty());

		const std::optional<Span<const MaterialProductTexture>> textures{ view->TryResolve(product.textures) };
		ASSERT_TRUE(textures.has_value());
		ASSERT_EQ(textures->size(), 2u);
		EXPECT_EQ((*textures)[0].offsetInBlock, 24u);
		EXPECT_EQ((*textures)[0].texture, (Guid{ 0x1111222233334444ull, 0x5555666677778888ull }));
		EXPECT_EQ((*textures)[0].parameterId, (Guid{ 0xAAAAull, 0xBBBBull }));
		EXPECT_EQ(view->TryResolve((*textures)[0].name), std::u8string_view{ u8"Albedo" });
		EXPECT_EQ((*textures)[0].addressOverride, 1u); // per-sample override(1=Wrap)
		EXPECT_EQ((*textures)[0].kind, static_cast<uint8_t>(MaterialTextureKind::Color));
		EXPECT_EQ((*textures)[0].addressOverrideV, 2u); // V だけ Clamp(0 = U と同じ)
		EXPECT_EQ((*textures)[0].filterOverride, 2u);   // Nearest
		EXPECT_EQ((*textures)[1].offsetInBlock, 28u);
		EXPECT_EQ((*textures)[1].texture, (Guid{ 1, 2 }));
		EXPECT_EQ((*textures)[1].parameterId, (Guid{ 0xCCCCull, 0xDDDDull }));
		EXPECT_EQ(view->TryResolve((*textures)[1].name), std::u8string_view{ u8"Normal" });
		EXPECT_EQ((*textures)[1].addressOverride, 3u); // per-sample override(3=Mirror)
		EXPECT_EQ((*textures)[1].kind, static_cast<uint8_t>(MaterialTextureKind::Normal)); // 欄の役割(既定テクスチャの選択)
		EXPECT_EQ((*textures)[1].addressOverrideV, 0u); // 旧 product と同じ = U と同じ
		EXPECT_EQ((*textures)[1].filterOverride, 0u);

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

		// レイトレースの所在([0] ベースカラー = Albedo.rgb × Tint.rgb × 0.5 / [1] マスク = Albedo.a / [2] しきい値 = 無し)。
		const std::optional<Span<const MaterialProductRtSource>> rtSources{ view->TryResolve(product.rtSources) };
		ASSERT_TRUE(rtSources.has_value());
		ASSERT_EQ(rtSources->size(), kMaterialRtSourceCount);
		EXPECT_EQ((*rtSources)[0].status, 1u);
		EXPECT_EQ((*rtSources)[0].textureIndex, 0u);
		EXPECT_EQ((*rtSources)[0].factorParameterId, (Guid{ 0x1112131415161718ull, 0x191A1B1C1D1E1F20ull }));
		EXPECT_EQ((*rtSources)[0].factorComponentCount, 3u);
		EXPECT_FLOAT_EQ((*rtSources)[0].constantScale.GetY(), 0.5f);
		EXPECT_EQ((*rtSources)[1].status, 1u);
		EXPECT_EQ((*rtSources)[1].textureChannel, 3u);
		EXPECT_EQ((*rtSources)[1].factorComponentCount, 0u);
		EXPECT_EQ((*rtSources)[2].status, 0u);
		EXPECT_EQ((*rtSources)[2].textureIndex, 0xFFu);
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

	TEST(MaterialProductBlobTest, CorruptSpanFailsOpen)
	{
		// 破損参照は「空 span」ではなく Open 失敗(= fail-loud。ロード失敗 → 再 cook)。開くときに root から届く全参照を
		// 検証する(Docs/Design/ProductVerifyOnce.md)ので、壊れた参照を持つ view はそもそも作られない。
		// 全参照の網羅は ProductVerifyOnceTest が見る。
		// ① 終端超過
		{
			const ProductStorage blob{ WithRootU32(kGoldenHex, kTexturesSpanOffsetField, 0xFFFFFF00u) };
			EXPECT_FALSE(ProductView<MaterialProduct>::Open(blob.Bytes()).has_value());
		}
		// ② tail の手前(header/root 領域)を指す offset
		{
			const ProductStorage blob{ WithRootU32(kGoldenHex, kTexturesSpanOffsetField, 8u) };
			EXPECT_FALSE(ProductView<MaterialProduct>::Open(blob.Bytes()).has_value());
		}
		// ③ 要素整列を満たさない offset(MaterialProductTexture は Guid を含む=8B 整列)
		{
			const ProductStorage blob{ WithRootU32(kGoldenHex, kTexturesSpanOffsetField, 0x39u) };
			EXPECT_FALSE(ProductView<MaterialProduct>::Open(blob.Bytes()).has_value());
		}
	}

	// CAS(内容アドレス共有ストア)チャンクの読み手。cooked product の DXIL チャンクは
	// C#(AssetCas)が product 隣接の cas/<先頭16B hex>.bin へ置き、行は ContentHash 参照になる。
	// このテストは C++ 読み手(ReadAssetBulkChunk)のパス規約(sibling cas/・大文字 hex・
	// rawSize 照合・欠落は fail-loud)を凍結する。
	TEST(MaterialProductBlobTest, ContentHashChunkReadsFromSiblingCasStore)
	{
		namespace fs = std::filesystem;
		const fs::path dir{ fs::path{ ::testing::TempDir() } / "ZenAssetCasTest" };
		fs::create_directories(dir / "cas");

		std::vector<std::byte> blob(300);
		for (size_t i = 0; i < blob.size(); ++i)
		{
			blob[i] = static_cast<std::byte>(i * 7);
		}
		BulkChunkRef ref{};
		ref.kind = BulkChunkKind::ContentHash;
		ref.rawSize = blob.size();
		for (int i = 0; i < 16; ++i)
		{
			ref.hash[i] = static_cast<std::byte>(i * 3 + 1); // 先頭 16B = xxHash128 相当(規約)
		}

		// C#(Convert.ToHexString)と同じ**大文字 hex**でファイル名を組む。
		std::string hex{};
		constexpr char kHex[]{ "0123456789ABCDEF" };
		for (int i = 0; i < 16; ++i)
		{
			const uint8_t b{ static_cast<uint8_t>(ref.hash[i]) };
			hex += kHex[b >> 4];
			hex += kHex[b & 0xF];
		}
		{
			std::ofstream file{ dir / "cas" / (hex + ".bin"), std::ios::binary };
			file.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
		}

		const std::u8string assetPath{ (dir / "dummy.znasset").u8string() }; // 本体は存在しなくてよい(CAS は独立解決)
		std::vector<std::byte> readBack{};
		EXPECT_TRUE(ReadAssetBulkChunk(assetPath.c_str(), ref, readBack));
		EXPECT_EQ(readBack, blob);

		// 宣言サイズ不一致 = 破損扱い(fail-loud)。
		BulkChunkRef wrongSize{ ref };
		wrongSize.rawSize = blob.size() + 1;
		EXPECT_FALSE(ReadAssetBulkChunk(assetPath.c_str(), wrongSize, readBack));

		// ストア欠落 = fail-loud(ロード失敗 → 再 cook が write-if-absent で復元する)。
		BulkChunkRef missing{ ref };
		missing.hash[0] = static_cast<std::byte>(0xEE);
		EXPECT_FALSE(ReadAssetBulkChunk(assetPath.c_str(), missing, readBack));

		std::error_code ec{};
		fs::remove_all(dir, ec);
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
