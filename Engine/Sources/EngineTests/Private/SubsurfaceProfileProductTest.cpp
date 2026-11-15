#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResSubsurfaceProfile.h>
#include <ZnEngine/Assets/Products/SubsurfaceProfileProduct.h>
#include <ZnEngine/Engine.products.generated.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

// サブサーフェスのプロファイル product(Docs/Design/SubsurfaceScattering.md §8.1 / §8.6)の言語境界 golden。
// バイト列は C# 側テスト(ZenEditor.Tests/SubsurfaceProfileCookerTests.Build_IsDeterministic_AndMatchesGolden)が書き出す
// 実出力(temp の ZenSubsurfaceProfileGolden.actual.hex)。割れたらレイアウト変更 = ProductVersion も変わっているはず
// (両側を同時に更新する)。
namespace
{
	using namespace zen;

	// Scatter Radius 2cm・色 (1, 0.5, 0.25) / Transmission 0.5 / Thickness 4cm / Shadow Thickness 0.75 /
	// Roughness 0.5・1.5 / Lobe Mix 0.25 / 境界の色 (0.25, 0.5, 1) / 透過の色 (1, 0.5, 0.25) / 法線の歪み 0.125 / PrePost。
	constexpr char kGoldenHex[] =
		"505A5242CB03AD7044000000540000000AD7A33C0AD7233C0AD7A33B0000003F0AD7233D0000403F0000003F0000C03F0000803E0000803E0000003F0000803F0000803F0000003F0000803E0000003E01000000";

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

	/** root 内の float 欄を書き換えた blob を作る(破損注入用。offset は root 先頭からの相対)。 */
	ProductStorage WithRootFloat(const size_t offsetInRoot, const float value)
	{
		ProductStorage storage{ FromHex(kGoldenHex) };
		std::memcpy(storage.MutableBytes().data() + sizeof(ProductBlobHeader) + offsetInRoot, &value, sizeof(value));
		return storage;
	}

	TEST(SubsurfaceProfileProductTest, GoldenBlobFromCSharpWriterParses)
	{
		ResSubsurfaceProfile profile{};
		EXPECT_FALSE(profile.IsLoaded());
		const uint32_t generationBefore{ profile.Generation() };
		ASSERT_TRUE(profile.LoadFromBlob(FromHex(kGoldenHex)));
		EXPECT_TRUE(profile.IsLoaded());
		EXPECT_NE(profile.Generation(), generationBefore) << "ロードで世代が進む(描画側が表を書き直す合図)";

		const SubsurfaceProfileData& data{ profile.Data() };
		EXPECT_NEAR(data.diffusionDistance[0], 0.02f, 1e-7f); // 2cm → m
		EXPECT_NEAR(data.diffusionDistance[1], 0.01f, 1e-7f);
		EXPECT_NEAR(data.diffusionDistance[2], 0.005f, 1e-7f);
		EXPECT_FLOAT_EQ(data.transmission, 0.5f);
		EXPECT_NEAR(data.thicknessScale, 0.04f, 1e-7f);
		EXPECT_FLOAT_EQ(data.shadowThickness, 0.75f);
		EXPECT_FLOAT_EQ(data.roughness0, 0.5f);
		EXPECT_FLOAT_EQ(data.roughness1, 1.5f);
		EXPECT_FLOAT_EQ(data.lobeMix, 0.25f);
		EXPECT_FLOAT_EQ(data.boundaryBleed[0], 0.25f);
		EXPECT_FLOAT_EQ(data.boundaryBleed[1], 0.5f);
		EXPECT_FLOAT_EQ(data.boundaryBleed[2], 1.0f);
		EXPECT_FLOAT_EQ(data.transmissionTint[0], 1.0f);
		EXPECT_FLOAT_EQ(data.transmissionTint[1], 0.5f);
		EXPECT_FLOAT_EQ(data.transmissionTint[2], 0.25f);
		EXPECT_FLOAT_EQ(data.transmissionNormalScale, 0.125f);
		EXPECT_EQ(data.albedoMode, kSubsurfaceAlbedoModePrePost);
	}

	TEST(SubsurfaceProfileProductTest, DefaultsMatchTheBuiltInSkinProfile)
	{
		// ロード前の既定値 = 肌(r.SSS.* の既定)。product の既定値とも同じ(プロファイル未指定の枠 0 と同じ見え方の根拠)。
		const SubsurfaceProfileData data{};
		const SubsurfaceProfileProduct product{};
		EXPECT_FLOAT_EQ(data.diffusionDistance[0], product.diffusionDistanceR);
		EXPECT_FLOAT_EQ(data.diffusionDistance[1], product.diffusionDistanceG);
		EXPECT_FLOAT_EQ(data.diffusionDistance[2], product.diffusionDistanceB);
		EXPECT_FLOAT_EQ(data.transmission, product.transmission);
		EXPECT_FLOAT_EQ(data.thicknessScale, product.thicknessScale);
		EXPECT_FLOAT_EQ(data.shadowThickness, product.shadowThickness);
		EXPECT_FLOAT_EQ(data.roughness0, product.roughness0);
		EXPECT_FLOAT_EQ(data.roughness1, product.roughness1);
		EXPECT_FLOAT_EQ(data.lobeMix, product.lobeMix);
		EXPECT_FLOAT_EQ(data.transmissionNormalScale, product.transmissionNormalScale);
		EXPECT_EQ(data.albedoMode, product.albedoMode);
		EXPECT_FLOAT_EQ(data.diffusionDistance[0], 0.003f);
	}

	TEST(SubsurfaceProfileProductTest, RejectsCorruptValues)
	{
		// NaN・負・未知の列挙値は描画側の除算や分岐を壊すので、ロードで落とす(黙って通さない)。
		{
			ResSubsurfaceProfile profile{};
			EXPECT_FALSE(profile.LoadFromBlob(WithRootFloat(offsetof(SubsurfaceProfileProduct, diffusionDistanceR),
				std::numeric_limits<float>::quiet_NaN())));
			EXPECT_FALSE(profile.IsLoaded());
		}
		{
			ResSubsurfaceProfile profile{};
			EXPECT_FALSE(profile.LoadFromBlob(WithRootFloat(offsetof(SubsurfaceProfileProduct, transmission), -1.0f)));
		}
		{
			ResSubsurfaceProfile profile{};
			ProductStorage storage{ FromHex(kGoldenHex) };
			storage.MutableBytes()[sizeof(ProductBlobHeader) + offsetof(SubsurfaceProfileProduct, albedoMode)] = std::byte{ 7 };
			EXPECT_FALSE(profile.LoadFromBlob(std::move(storage)));
		}
		{
			// 壊れた先頭(magic 不一致)。
			ResSubsurfaceProfile profile{};
			ProductStorage storage{ FromHex(kGoldenHex) };
			storage.MutableBytes()[0] = std::byte{ 0 };
			EXPECT_FALSE(profile.LoadFromBlob(std::move(storage)));
		}
	}

	TEST(SubsurfaceProfileProductTest, ClampsValuesThatWouldBreakTheShader)
	{
		// 拡散距離 0 は 0 で割る式に入る → 下限(0.01mm)へ丸める。ローブの重みは 0..1。
		ResSubsurfaceProfile profile{};
		ProductStorage storage{ WithRootFloat(offsetof(SubsurfaceProfileProduct, diffusionDistanceB), 0.0f) };
		const float lobeMix{ 3.0f };
		std::memcpy(storage.MutableBytes().data() + sizeof(ProductBlobHeader) + offsetof(SubsurfaceProfileProduct, lobeMix),
			&lobeMix, sizeof(lobeMix));
		ASSERT_TRUE(profile.LoadFromBlob(std::move(storage)));
		EXPECT_GT(profile.Data().diffusionDistance[2], 0.0f);
		EXPECT_FLOAT_EQ(profile.Data().lobeMix, 1.0f);
	}
}
