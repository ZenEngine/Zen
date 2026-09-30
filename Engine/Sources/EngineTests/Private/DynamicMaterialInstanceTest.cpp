#include <cstddef>
#include <cstdint>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>

#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Engine.products.generated.h>

#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#include <ZenTesting/TempDirectory.h>

// Dynamic Material Instance(Docs/Design/DynamicMaterialInstance.md): cook 済み ResMaterial(親)から作る実行時個体。
// 親のパラメータブロック/表/DXIL を見せつつ、値の書き換え(UE の UMaterialInstanceDynamic と同名 API)が
// 自分のブロックだけに効き、世代が進み、Clear/Copy/Interpolate が契約どおり動くことを検証する。
namespace
{
	using namespace zen;

	// MaterialProductBlobTest と同じ golden blob(パラメータ Roughness@0 Float1 / Tint@4 Float3、テクスチャ Albedo@24 / Normal@28)。
	constexpr char kGoldenHex[] =
		"505A524245821152500000003801000060000000080000000000000001000000020000006800000002000000E800000002000000010000000000803E0300000004000000050000000600000007000000000000000800000038010000000000004341464542414245180000000000000044443333222211118888777766665555AAAA000000000000BBBB000000000000D80000000600000001000000000000001C0000000000000001000000000000000200000000000000CCCC000000000000DDDD000000000000DE000000060000000300000000000000416C6265646F4E6F726D616C000000000807060504030201100F0E0D0C0B0A09280100000900000000000000010000001817161514131211201F1E1D1C1B1A1931010000040000000400000003000000526F7567686E65737354696E74000000";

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

	/** 32B のパラメータブロック: Roughness=0.5 / Tint=(1,0,0) / テクスチャ欄 2 つ = 0。 */
	std::vector<std::byte> MakeParamBlock()
	{
		std::vector<std::byte> block(32);
		const float values[4]{ 0.5f, 1.0f, 0.0f, 0.0f };
		std::memcpy(block.data(), values, sizeof(values));
		return block;
	}

	class DynamicMaterialInstanceTest : public ::testing::Test
	{
	protected:
		void SetUp() override
		{
			_dir = _scratch.Path();
			std::filesystem::create_directories(_dir);
			_manager.RegisterResourceType<ResMaterial>();
		}
		void TearDown() override
		{
			std::error_code ec{};
			std::filesystem::remove_all(_dir, ec);
		}

		/** golden blob + 9 本のダミー bulk(index 0 = パラメータブロック・1.. = DXIL 代わりの数バイト)で親を書き、LoadSync する。 */
		TResourcePtr<ResMaterial> LoadParent(const Guid& guid)
		{
			const std::vector<std::byte> payload{ FromHex(kGoldenHex) };
			std::vector<std::vector<std::byte>> storage{};
			storage.push_back(MakeParamBlock());
			for (int i = 1; i < 9; ++i)
			{
				storage.push_back(std::vector<std::byte>(8, static_cast<std::byte>(0x40 + i)));
			}
			std::vector<Span<const std::byte>> bulks{};
			for (const auto& b : storage) { bulks.emplace_back(b.data(), b.size()); }

			AssetFileHeader header{};
			header.assetGuid = guid;
			header.assetTypeId = ResMaterial::kTypeId;
			header.schemaVersion = ProductTraits<MaterialProduct>::kVersion;
			header.isProduct = true;
			const std::u8string path{ (_dir / (std::to_string(guid.low) + ".znasset")).u8string() };
			if (!SaveAssetFile(path.c_str(), header, Span<const std::byte>{ payload.data(), payload.size() },
				Span<const Span<const std::byte>>{ bulks.data(), bulks.size() }))
			{
				return {};
			}
			_manager.RegisterAssetPath(ResourceId{ guid }, path);
			return _manager.LoadSync<ResMaterial>(ResourceId{ guid });
		}

		static float ReadFloat(Span<const std::byte> block, size_t offset)
		{
			float v{};
			std::memcpy(&v, block.data() + offset, sizeof(v));
			return v;
		}

		zen::test::TempDirectory _scratch{ "zen_dmi" }; // 実行ごとに一意(random_seed はシャッフル無しだと 0)
		std::filesystem::path _dir{};
		ResourceManager _manager{};
	};

	TEST_F(DynamicMaterialInstanceTest, InstanceMirrorsParentAndSharesShaderBytes)
	{
		const Guid parentGuid{ 0xD1A1, 0x1 };
		const TResourcePtr<ResMaterial> parent{ LoadParent(parentGuid) };
		ASSERT_TRUE(parent.IsValid());
		EXPECT_FALSE(parent->IsDynamicInstance());

		const TResourcePtr<ResMaterial> instance{
			_manager.AddProcedural<ResMaterial>(ResMaterial::CreateDynamicInstance(parent.Get(), Guid{ 0xD1A1, 0x100 })) };
		ASSERT_TRUE(instance.IsValid());
		EXPECT_TRUE(instance->IsDynamicInstance());
		EXPECT_EQ(instance->DynamicParentId(), parentGuid);
		// 行は Ready(procedural)= 結線側の TryGet で引ける。
		EXPECT_TRUE(_manager.TryGet<ResMaterial>(ResourceId{ Guid{ 0xD1A1, 0x100 } }).IsValid());

		// ブロック/表/ハッシュ/モードは親の写し・DXIL は親のバイト列(PSO は SourceHash で共有される)。
		ASSERT_EQ(instance->ParamBlock().size(), parent->ParamBlock().size());
		EXPECT_EQ(std::memcmp(instance->ParamBlock().data(), parent->ParamBlock().data(), parent->ParamBlock().size()), 0);
		EXPECT_EQ(instance->Parameters().size(), 2u);
		EXPECT_EQ(instance->Textures().size(), 2u);
		EXPECT_EQ(instance->SourceHash(), parent->SourceHash());
		EXPECT_EQ(instance->BlendMode(), parent->BlendMode());
		EXPECT_EQ(instance->HasPixelShader(), parent->HasPixelShader());
		ASSERT_EQ(instance->PixelShader().size(), parent->PixelShader().size());
		EXPECT_EQ(instance->PixelShader().data(), parent->PixelShader().data());
		EXPECT_EQ(instance->Name(instance->Parameters()[0].name), std::u8string_view{ u8"Roughness" });
		EXPECT_EQ(instance->Name(instance->Textures()[1].name), std::u8string_view{ u8"Normal" });
		// 動的インスタンスは自分の bulk を持たない(evict 対象外。常駐は親に従う)。
		EXPECT_FALSE(instance->SupportsBulkEviction());
		EXPECT_EQ(instance->HasBulkResident(), parent->HasBulkResident());
	}

	TEST_F(DynamicMaterialInstanceTest, SetAndGetParametersOnlyTouchTheInstance)
	{
		const TResourcePtr<ResMaterial> parent{ LoadParent(Guid{ 0xD1A1, 0x2 }) };
		ASSERT_TRUE(parent.IsValid());
		ResMaterial instance{ ResMaterial::CreateDynamicInstance(parent.Get(), Guid{ 0xD1A1, 0x200 }) };
		const uint32_t generation0{ instance.DynamicGeneration() };

		float scalar{};
		ASSERT_TRUE(instance.GetScalarParameterValue(StringView{ u8"Roughness" }, scalar));
		EXPECT_FLOAT_EQ(scalar, 0.5f);
		EXPECT_TRUE(instance.SetScalarParameterValue(StringView{ u8"Roughness" }, 0.25f));
		ASSERT_TRUE(instance.GetScalarParameterValue(StringView{ u8"Roughness" }, scalar));
		EXPECT_FLOAT_EQ(scalar, 0.25f);
		EXPECT_GT(instance.DynamicGeneration(), generation0);
		EXPECT_FLOAT_EQ(ReadFloat(parent->ParamBlock(), 0), 0.5f); // 親は不変

		// Float3 の表へ RGBA を書く = 使用成分(3)だけ。読みは A=1 で埋まる。
		const float rgba[4]{ 0.1f, 0.2f, 0.3f, 0.4f };
		EXPECT_TRUE(instance.SetVectorParameterValue(StringView{ u8"Tint" }, rgba));
		float out[4]{};
		ASSERT_TRUE(instance.GetVectorParameterValue(StringView{ u8"Tint" }, out));
		EXPECT_FLOAT_EQ(out[0], 0.1f);
		EXPECT_FLOAT_EQ(out[1], 0.2f);
		EXPECT_FLOAT_EQ(out[2], 0.3f);
		EXPECT_FLOAT_EQ(out[3], 1.0f);
		EXPECT_FLOAT_EQ(ReadFloat(instance.ParamBlock(), 16), 0.0f); // 4 成分目(offset 16)は書かれない

		// 未知の名前 / 動的でない資産への書き込みは false。読みは親でもできる(UE の GetScalarParameterValue と同じ)。
		EXPECT_FALSE(instance.SetScalarParameterValue(StringView{ u8"Nope" }, 1.0f));
		EXPECT_FALSE(instance.GetScalarParameterValue(StringView{ u8"Nope" }, scalar));
		ResMaterial& parentMutable{ const_cast<ResMaterial&>(*parent) };
		EXPECT_FALSE(parentMutable.SetScalarParameterValue(StringView{ u8"Roughness" }, 0.0f));
		EXPECT_FALSE(parentMutable.ClearParameterValues());
		ASSERT_TRUE(parent->GetScalarParameterValue(StringView{ u8"Roughness" }, scalar));
		EXPECT_FLOAT_EQ(scalar, 0.5f);
	}

	TEST_F(DynamicMaterialInstanceTest, TextureOverridesResolveThroughEffectiveTexture)
	{
		const TResourcePtr<ResMaterial> parent{ LoadParent(Guid{ 0xD1A1, 0x3 }) };
		ASSERT_TRUE(parent.IsValid());
		ResMaterial instance{ ResMaterial::CreateDynamicInstance(parent.Get(), Guid{ 0xD1A1, 0x300 }) };

		const Guid albedoFromProduct{ 0x1111222233334444ull, 0x5555666677778888ull };
		EXPECT_EQ(instance.EffectiveTexture(0), albedoFromProduct);
		Guid texture{};
		ASSERT_TRUE(instance.GetTextureParameterValue(StringView{ u8"Albedo" }, texture));
		EXPECT_EQ(texture, albedoFromProduct);

		const Guid replacement{ 0xABC, 0xDEF };
		EXPECT_TRUE(instance.SetTextureParameterValue(StringView{ u8"Albedo" }, replacement));
		EXPECT_EQ(instance.EffectiveTexture(0), replacement);
		EXPECT_EQ(instance.EffectiveTexture(1), (Guid{ 1, 2 })); // 隣は不変
		ASSERT_TRUE(instance.GetTextureParameterValue(StringView{ u8"Albedo" }, texture));
		EXPECT_EQ(texture, replacement);
		EXPECT_FALSE(instance.SetTextureParameterValue(StringView{ u8"Nope" }, replacement));
		// 無効 Guid で戻す = 親のテクスチャへ。
		EXPECT_TRUE(instance.SetTextureParameterValue(StringView{ u8"Albedo" }, Guid{}));
		EXPECT_EQ(instance.EffectiveTexture(0), albedoFromProduct);
		EXPECT_EQ(instance.EffectiveTexture(99), Guid{}); // 範囲外は無効
		// 親(表なしの上書き)は product の値。
		EXPECT_EQ(parent->EffectiveTexture(0), albedoFromProduct);
	}

	TEST_F(DynamicMaterialInstanceTest, ClearCopyAndInterpolateFollowUeSemantics)
	{
		const TResourcePtr<ResMaterial> parent{ LoadParent(Guid{ 0xD1A1, 0x4 }) };
		ASSERT_TRUE(parent.IsValid());
		ResMaterial a{ ResMaterial::CreateDynamicInstance(parent.Get(), Guid{ 0xD1A1, 0x400 }) };
		ResMaterial b{ ResMaterial::CreateDynamicInstance(parent.Get(), Guid{ 0xD1A1, 0x401 }) };
		ResMaterial c{ ResMaterial::CreateDynamicInstance(parent.Get(), Guid{ 0xD1A1, 0x402 }) };

		EXPECT_TRUE(a.SetScalarParameterValue(StringView{ u8"Roughness" }, 1.0f));
		EXPECT_TRUE(a.SetTextureParameterValue(StringView{ u8"Albedo" }, Guid{ 7, 7 }));
		// Clear = 親の値へ(テクスチャ上書きも消える)。
		const uint32_t before{ a.DynamicGeneration() };
		EXPECT_TRUE(a.ClearParameterValues());
		EXPECT_GT(a.DynamicGeneration(), before);
		float scalar{};
		ASSERT_TRUE(a.GetScalarParameterValue(StringView{ u8"Roughness" }, scalar));
		EXPECT_FLOAT_EQ(scalar, 0.5f);
		EXPECT_EQ(a.EffectiveTexture(0), (Guid{ 0x1111222233334444ull, 0x5555666677778888ull }));

		// Copy = 同じ親の別個体の値(テクスチャ上書き込み)を写す。
		EXPECT_TRUE(b.SetScalarParameterValue(StringView{ u8"Roughness" }, 1.0f));
		EXPECT_TRUE(b.SetTextureParameterValue(StringView{ u8"Normal" }, Guid{ 9, 9 }));
		EXPECT_TRUE(a.CopyParameterOverrides(b));
		ASSERT_TRUE(a.GetScalarParameterValue(StringView{ u8"Roughness" }, scalar));
		EXPECT_FLOAT_EQ(scalar, 1.0f);
		EXPECT_EQ(a.EffectiveTexture(1), (Guid{ 9, 9 }));
		// 別のグラフ(ブロック長が違う)からは写せない。
		const std::byte tiny[4]{};
		const ResMaterial other{ ResMaterial::FromParamBlock(Guid{ 0xF00, 0x1 }, Span<const std::byte>{ tiny, 4 }) };
		EXPECT_FALSE(a.CopyParameterOverrides(other));

		// Interpolate: 全パラメータを線形補間(Roughness 1.0 と 0.5 の中点 = 0.75。Tint も成分ごと)。テクスチャは近い側。
		EXPECT_TRUE(c.InterpolateParameters(b, a, 0.0f));
		ASSERT_TRUE(c.GetScalarParameterValue(StringView{ u8"Roughness" }, scalar));
		EXPECT_FLOAT_EQ(scalar, 1.0f);
		ResMaterial d{ ResMaterial::CreateDynamicInstance(parent.Get(), Guid{ 0xD1A1, 0x403 }) }; // 親の値(0.5)
		EXPECT_TRUE(d.SetTextureParameterValue(StringView{ u8"Normal" }, Guid{ 5, 5 }));
		EXPECT_TRUE(c.InterpolateParameters(b, d, 0.5f));
		ASSERT_TRUE(c.GetScalarParameterValue(StringView{ u8"Roughness" }, scalar));
		EXPECT_FLOAT_EQ(scalar, 0.75f);
		EXPECT_EQ(c.EffectiveTexture(1), (Guid{ 5, 5 })); // alpha >= 0.5 は b 側
		EXPECT_TRUE(c.InterpolateParameters(b, d, 0.25f));
		EXPECT_EQ(c.EffectiveTexture(1), (Guid{ 9, 9 })); // alpha < 0.5 は a 側
		ASSERT_TRUE(c.GetScalarParameterValue(StringView{ u8"Roughness" }, scalar));
		EXPECT_FLOAT_EQ(scalar, 0.875f);
		// alpha はクランプ。
		EXPECT_TRUE(c.InterpolateParameters(b, d, 5.0f));
		ASSERT_TRUE(c.GetScalarParameterValue(StringView{ u8"Roughness" }, scalar));
		EXPECT_FLOAT_EQ(scalar, 0.5f);
		EXPECT_FALSE(c.InterpolateParameters(other, d, 0.5f));

		// 動的インスタンスを親にして作ると、根は cook 済みの親・値は元個体の現在値。
		const TResourcePtr<ResMaterial> bPinned{ _manager.AddProcedural<ResMaterial>(std::move(b)) };
		const ResMaterial child{ ResMaterial::CreateDynamicInstance(bPinned.Get(), Guid{ 0xD1A1, 0x404 }) };
		EXPECT_EQ(child.DynamicParentId(), (Guid{ 0xD1A1, 0x4 }));
		ASSERT_TRUE(child.GetScalarParameterValue(StringView{ u8"Roughness" }, scalar));
		EXPECT_FLOAT_EQ(scalar, 1.0f);
		EXPECT_EQ(child.EffectiveTexture(1), (Guid{ 9, 9 }));
	}
}
