#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResMaterialParameterCollection.h>
#include <ZnEngine/Assets/Products/MaterialParameterCollectionProduct.h>
#include <ZnEngine/Engine.products.generated.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

// Material Parameter Collection product(Docs/Design/MaterialParameterCollection.md)の言語境界 golden。
// バイト列は C# 側テスト(ZenEditor.Tests/MaterialCookerTests.MaterialParameterCollectionCooker_LaysOutOneRegisterPerParameter)
// が書き出す実出力(temp の ZenMaterialParameterCollectionGolden.actual.hex)。割れたらレイアウト変更 = ProductVersion も
// 変わっているはず(両側を同時に更新する)。
namespace
{
	using namespace zen;

	// スカラ "Wetness"(0.25) / "Wind"(2.0・固定 Guid) / ベクトル "TeamColor"(1, 0.5, 0, 1)= 3 レジスタ。
	constexpr char kGoldenHex[] =
		"505A52422562FF1C10000000C40000002000000003000000940000000C000000203DB33641F1620362011C620344829F8000000007000000000000000100000011111111222233334444555555555555870000000400000001000000010000009357E9927BEFF890C663D3FC3808C8418B0000000900000002000000040000005765746E65737357696E645465616D436F6C6F720000803E000000000000000000000000000000400000000000000000000000000000803F0000003F000000000000803F";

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

	TEST(MaterialParameterCollectionProductTest, GoldenBlobFromCSharpWriterParses)
	{
		ResMaterialParameterCollection collection{};
		ASSERT_TRUE(collection.LoadFromBlob(FromHex(kGoldenHex)));
		EXPECT_TRUE(collection.IsLoaded());
		EXPECT_EQ(collection.RegisterCount(), 3u);
		ASSERT_EQ(collection.Parameters().size(), 3u);
		ASSERT_EQ(collection.Values().size(), 12u);

		const ResMaterialParameterCollection::Parameter* wetness{ collection.FindParameter(StringView{ u8"Wetness" }) };
		ASSERT_NE(wetness, nullptr);
		EXPECT_EQ(wetness->registerIndex, 0u);
		EXPECT_EQ(wetness->componentCount, 1u);
		EXPECT_TRUE(wetness->parameterId.IsValid()); // 未採番は名前から決定的に採番される
		const ResMaterialParameterCollection::Parameter* wind{ collection.FindParameter(StringView{ u8"Wind" }) };
		ASSERT_NE(wind, nullptr);
		EXPECT_EQ(wind->registerIndex, 1u);
		EXPECT_EQ(wind->parameterId, (Guid{ 0x3333222211111111ull, 0x5555555555554444ull })); // 固定 Guid(C# 側 Guid.Parse の LE バイト列)
		EXPECT_EQ(collection.FindParameter(wind->parameterId), wind);
		const ResMaterialParameterCollection::Parameter* team{ collection.FindParameter(StringView{ u8"TeamColor" }) };
		ASSERT_NE(team, nullptr);
		EXPECT_EQ(team->registerIndex, 2u);
		EXPECT_EQ(team->componentCount, 4u);
		EXPECT_EQ(collection.FindParameter(StringView{ u8"NoSuchParameter" }), nullptr);

		// 既定値(スカラは x 成分・他は 0)。
		float value[4]{};
		ASSERT_TRUE(collection.GetValue(StringView{ u8"Wetness" }, value));
		EXPECT_FLOAT_EQ(value[0], 0.25f);
		EXPECT_FLOAT_EQ(value[1], 0.0f);
		ASSERT_TRUE(collection.GetValue(StringView{ u8"Wind" }, value));
		EXPECT_FLOAT_EQ(value[0], 2.0f);
		ASSERT_TRUE(collection.GetValue(StringView{ u8"TeamColor" }, value));
		EXPECT_FLOAT_EQ(value[0], 1.0f);
		EXPECT_FLOAT_EQ(value[1], 0.5f);
		EXPECT_FLOAT_EQ(value[2], 0.0f);
		EXPECT_FLOAT_EQ(value[3], 1.0f);
		EXPECT_FALSE(collection.GetValue(StringView{ u8"NoSuchParameter" }, value));
	}

	TEST(MaterialParameterCollectionProductTest, SetAdvancesGenerationAndWritesRegisters)
	{
		ResMaterialParameterCollection collection{};
		ASSERT_TRUE(collection.LoadFromBlob(FromHex(kGoldenHex)));
		const uint32_t generation{ collection.Generation() };

		EXPECT_TRUE(collection.SetScalar(StringView{ u8"Wetness" }, 0.75f));
		EXPECT_EQ(collection.Generation(), generation + 1);
		EXPECT_FLOAT_EQ(collection.Values()[0], 0.75f);
		EXPECT_FLOAT_EQ(collection.Values()[4], 2.0f); // 隣のレジスタは無傷

		EXPECT_TRUE(collection.SetVector(StringView{ u8"TeamColor" }, 0.0f, 0.0f, 1.0f, 0.5f));
		EXPECT_EQ(collection.Generation(), generation + 2);
		EXPECT_FLOAT_EQ(collection.Values()[8], 0.0f);
		EXPECT_FLOAT_EQ(collection.Values()[10], 1.0f);
		EXPECT_FLOAT_EQ(collection.Values()[11], 0.5f);

		// 未知の名前は何も変えない(世代も進まない)。
		EXPECT_FALSE(collection.SetScalar(StringView{ u8"NoSuchParameter" }, 1.0f));
		EXPECT_EQ(collection.Generation(), generation + 2);
	}

	TEST(MaterialParameterCollectionProductTest, VersionMismatchAndBrokenDefaultsFailLoad)
	{
		ProductStorage bumped{ FromHex(kGoldenHex) };
		const uint32_t wrongVersion{ ProductTraits<MaterialParameterCollectionProduct>::kVersion ^ 1u };
		std::memcpy(bumped.MutableBytes().data() + 4, &wrongVersion, sizeof(wrongVersion));
		ResMaterialParameterCollection collection{};
		EXPECT_FALSE(collection.LoadFromBlob(std::move(bumped)));
		EXPECT_FALSE(collection.IsLoaded());
	}
}
