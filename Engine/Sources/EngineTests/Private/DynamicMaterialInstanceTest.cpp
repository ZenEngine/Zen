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
#include <optional>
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
		"505A52422237E4939800000020020000A800000008000000000000000100000002000000B0000000020000004001000002000000010000000000803E0300000004000000050000000600000007000000000000000800000090010000000000009001000003000000000000000000000000000000000000002002000000000000200200000000000000000000000000000000000000000000000000000900000025000000000000004341464542414245180000000000000044443333222211118888777766665555AAAA000000000000BBBB0000000000003001000006000000010002020000000000000000000000001C0000000000000001000000000000000200000000000000CCCC000000000000DDDD000000000000360100000600000003020000000000000000000000000000416C6265646F4E6F726D616C000000000807060504030201100F0E0D0C0B0A09800100000900000000000000010000001817161514131211201F1E1D1C1B1A1989010000040000000400000003000000526F7567686E65737354696E7400000001000000000000001817161514131211201F1E1D1C1B1A19000300000000003F0000003F0000003F0000000000000000010003000000000000000000000000000000000000000000000000000000803F0000803F0000803F000000000000000000FF00000000000000000000000000000000000000000000000000000000803F0000803F0000803F0000000000000000";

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

		/**
		* golden blob + 9 本のダミー bulk(index 0 = パラメータブロック・1.. = DXIL 代わりの数バイト)で親を書き、LoadSync する。
		* payloadOverride = golden の代わりに書く product(破損の検証用)。
		*/
		TResourcePtr<ResMaterial> LoadParent(const Guid& guid, const std::vector<std::byte>* payloadOverride = nullptr)
		{
			const std::vector<std::byte> payload{ payloadOverride != nullptr ? *payloadOverride : FromHex(kGoldenHex) };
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

	// レイトレースの所在(golden: ベースカラー = Albedo.rgb × Tint.rgb × 0.5 / マスク = Albedo.a / しきい値 = 無し)が
	// ブロック内オフセットへ解決され、動的インスタンスも同じ所在を持つ(Docs/Design/RayTracing.md §2.1)。
	TEST_F(DynamicMaterialInstanceTest, RtSourcesResolveToBlockOffsets)
	{
		const TResourcePtr<ResMaterial> parent{ LoadParent(Guid{ 0xD1, 0x7 }) };
		ASSERT_TRUE(parent.IsValid());
		const MaterialRtSource& baseColor{ parent->RtSource(kMaterialRtSourceBaseColor) };
		EXPECT_TRUE(baseColor.valid);
		EXPECT_EQ(baseColor.textureRefOffset, 24u); // Albedo の欄
		EXPECT_EQ(baseColor.factorOffset, 4u);      // Tint の先頭成分
		EXPECT_EQ(baseColor.factorComponentCount, 3u);
		EXPECT_FLOAT_EQ(baseColor.constantScale[0], 0.5f);
		EXPECT_FLOAT_EQ(baseColor.constantScale[2], 0.5f);
		const MaterialRtSource& opacity{ parent->RtSource(kMaterialRtSourceOpacity) };
		EXPECT_TRUE(opacity.valid);
		EXPECT_EQ(opacity.textureRefOffset, 24u);
		EXPECT_EQ(opacity.textureChannel, 3u);
		EXPECT_EQ(opacity.factorOffset, MaterialRtSource::kNone);
		EXPECT_FALSE(parent->RtSource(kMaterialRtSourceClipValue).valid);

		const ResMaterial instance{ ResMaterial::CreateDynamicInstance(parent.Get(), Guid{ 0xD1, 0x8 }) };
		EXPECT_EQ(instance.RtSource(kMaterialRtSourceBaseColor).factorOffset, 4u);
		EXPECT_EQ(instance.RtSource(kMaterialRtSourceOpacity).textureChannel, 3u);
	}

	// 所在が表に無いパラメータを指す product は破損としてロードに失敗する(RT が範囲外を読まない)。
	TEST_F(DynamicMaterialInstanceTest, RtSourceWithUnknownParameterFailsLoad)
	{
		std::vector<std::byte> payload{ FromHex(kGoldenHex) };
		// Tint の Guid(0x1112131415161718, 0x191A1B1C1D1E1F20 の LE)は パラメータ表 と ベースカラーの所在 の 2 か所にある。
		std::vector<std::byte> tintId(16);
		const uint64_t words[2]{ 0x1112131415161718ull, 0x191A1B1C1D1E1F20ull };
		std::memcpy(tintId.data(), words, sizeof(words));
		std::vector<size_t> hits{};
		for (size_t i{ 0 }; i + tintId.size() <= payload.size(); ++i)
		{
			if (std::memcmp(payload.data() + i, tintId.data(), tintId.size()) == 0)
			{
				hits.push_back(i);
			}
		}
		ASSERT_EQ(hits.size(), 2u);
		// どちらが所在かは blob の配置次第なので、パラメータ表の側を残す方を選ぶ(パラメータ表を壊すと別の理由で落ちる)。
		const ProductView<MaterialProduct> view{ *ProductView<MaterialProduct>::Open(Span<const std::byte>{ payload.data(), payload.size() }) };
		const std::optional<Span<const MaterialProductRtSource>> sources{ view.TryResolve(view.Root().rtSources) };
		ASSERT_TRUE(sources.has_value());
		ASSERT_EQ(sources->size(), kMaterialRtSourceCount);
		const size_t rtAt{ static_cast<size_t>(reinterpret_cast<const std::byte*>(&(*sources)[0].factorParameterId) - payload.data()) };
		ASSERT_TRUE(rtAt == hits[0] || rtAt == hits[1]);
		payload[rtAt] = static_cast<std::byte>(0x99);

		EXPECT_FALSE(LoadParent(Guid{ 0xD1, 0x9 }, &payload).IsValid());
	}

	// 「受けた」しきい値に係数の参照が無い product(status 1・成分数 0)は破損としてロードに失敗する
	// (しきい値は RT が無条件に読むので、通すとブロック外を読む)。
	TEST_F(DynamicMaterialInstanceTest, RtClipValueWithoutFactorFailsLoad)
	{
		std::vector<std::byte> payload{ FromHex(kGoldenHex) };
		const ProductView<MaterialProduct> view{ *ProductView<MaterialProduct>::Open(Span<const std::byte>{ payload.data(), payload.size() }) };
		const std::optional<Span<const MaterialProductRtSource>> sources{ view.TryResolve(view.Root().rtSources) };
		ASSERT_TRUE(sources.has_value());
		ASSERT_EQ(sources->size(), kMaterialRtSourceCount);
		const MaterialProductRtSource& clip{ (*sources)[kMaterialRtSourceClipValue] };
		ASSERT_EQ(clip.status, 0u);
		ASSERT_EQ(clip.factorComponentCount, 0u);
		const size_t statusAt{ static_cast<size_t>(reinterpret_cast<const std::byte*>(&clip.status) - payload.data()) };
		payload[statusAt] = static_cast<std::byte>(1);

		EXPECT_FALSE(LoadParent(Guid{ 0xD1, 0xA }, &payload).IsValid());
	}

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

	//--- cook 済みのマテリアルインスタンス(Docs/Design/MaterialInstance.md: 根の Guid + 上書きだけ)-------------------

	// C# の生成 writer の出力(ZenEditor.Tests/MaterialProductGoldenTests.cs の InstanceGoldenHex と同じバイト列)。根 = Guid{ 0xD1, 0x7 }。
	// 上書き: Roughness = 0.9 / Tint = (0, 1, 0) / 根に無い ID(飛ばされる)/ Albedo = Guid{ 0x77, 0x88 } / Normal = 明示的な解除。
	constexpr char kInstanceGoldenHex[] =
		"505A52422237E4939800000060010000A800000000000000000000000000000000000000A800000000000000A800000000000000000000000000000000000000000000000000000000000000000000000000000000000000A800000000000000A800000000000000D1000000000000000700000000000000A800000003000000200100000200000000000000000000000000000000000000000000000000000000000000000000000807060504030201100F0E0D0C0B0A09010000006666663F000000000000000000000000000000001817161514131211201F1E1D1C1B1A1903000000000000000000803F000000000000000000000000ADDE000000000000EFBE000000000000010000000000E04000000000000000000000000000000000AAAA000000000000BBBB00000000000077000000000000008800000000000000CCCC000000000000DDDD00000000000000000000000000000000000000000000";

	class CookedMaterialInstanceTest : public DynamicMaterialInstanceTest
	{
	protected:
		/** インスタンスの product を書いて登録する(imports = Hard import。通常は根)。LoadSync はしない。 */
		ResourceId RegisterInstance(const Guid& guid, std::vector<Guid> imports)
		{
			const std::vector<std::byte> payload{ FromHex(kInstanceGoldenHex) };
			AssetFileHeader header{};
			header.assetGuid = guid;
			header.assetTypeId = ResMaterial::kTypeId;
			header.schemaVersion = ProductTraits<MaterialProduct>::kVersion;
			header.isProduct = true;
			for (const Guid& import : imports)
			{
				header.imports.push_back(AssetImportRow{ .guid = import, .kind = AssetRefKind::Hard });
			}
			const std::u8string path{ (_dir / ("mi" + std::to_string(guid.low) + ".znasset")).u8string() };
			EXPECT_TRUE(SaveAssetFile(path.c_str(), header, Span<const std::byte>{ payload.data(), payload.size() }));
			_manager.RegisterAssetPath(ResourceId{ guid }, path);
			return ResourceId{ guid };
		}
	};

	// 根へ結び付き、表・SourceHash・シェーダは根のもの、ブロックは根の既定 + 上書き。根に無い ID の上書きは飛ばす。
	// テクスチャ: 上書きあり = その値、明示的な解除 = 無効(欠落用の既定で結線される)、上書きなし = 根の値。
	TEST_F(CookedMaterialInstanceTest, LinksToRootAndAppliesOverridesOnRootDefaults)
	{
		const TResourcePtr<ResMaterial> root{ LoadParent(Guid{ 0xD1, 0x7 }) };
		ASSERT_TRUE(root.IsValid());
		const ResourceId miId{ RegisterInstance(Guid{ 0x11, 0x22 }, { Guid{ 0xD1, 0x7 } }) };
		const TResourcePtr<ResMaterial> mi{ _manager.LoadSync<ResMaterial>(miId) };
		ASSERT_TRUE(mi.IsValid());

		EXPECT_TRUE(mi->HasInstanceRoot());
		EXPECT_FALSE(mi->IsDynamicInstance()) << "cook 済みのインスタンスは値 API の対象外";
		EXPECT_EQ(mi->InstanceRoot(), root.Get());
		EXPECT_EQ(mi->SourceHash(), root->SourceHash()) << "PSO を共有しない";
		EXPECT_EQ(mi->Parameters().data(), root->Parameters().data()) << "表を複製している";
		EXPECT_EQ(mi->PixelShader().data(), root->PixelShader().data()) << "DXIL を複製している";
		EXPECT_FALSE(mi->SupportsBulkEviction());

		const Span<const std::byte> block{ mi->ParamBlock() };
		ASSERT_EQ(block.size(), root->ParamBlock().size());
		EXPECT_FLOAT_EQ(ReadFloat(block, 0), 0.9f); // Roughness の上書き
		EXPECT_FLOAT_EQ(ReadFloat(block, 4), 0.0f); // Tint の上書き (0, 1, 0)
		EXPECT_FLOAT_EQ(ReadFloat(block, 8), 1.0f);
		EXPECT_FLOAT_EQ(ReadFloat(block, 12), 0.0f);
		EXPECT_FLOAT_EQ(ReadFloat(root->ParamBlock(), 0), 0.5f) << "根のブロックを書き換えた";

		EXPECT_EQ(mi->EffectiveTexture(0), (Guid{ 0x77, 0x88 }));
		EXPECT_EQ(mi->EffectiveTexture(1), Guid{}) << "明示的な解除が根の値の継承になった";
		EXPECT_EQ(root->EffectiveTexture(1), (Guid{ 1, 2 }));
	}

	// 根を読み直すと、インスタンスも読み直されて新しい世代の根へ結び直す(根の値の変更がそのまま届く)。
	TEST_F(CookedMaterialInstanceTest, RootReloadRelinksTheInstance)
	{
		const TResourcePtr<ResMaterial> root{ LoadParent(Guid{ 0xD1, 0x7 }) };
		ASSERT_TRUE(root.IsValid());
		const ResourceId miId{ RegisterInstance(Guid{ 0x11, 0x23 }, { Guid{ 0xD1, 0x7 } }) };
		ASSERT_TRUE(_manager.LoadSync<ResMaterial>(miId).IsValid());

		const auto reloaded{ _manager.Reload(ResourceId{ Guid{ 0xD1, 0x7 } }) };
		EXPECT_TRUE(std::any_of(reloaded.begin(), reloaded.end(), [&](const auto& entry) { return entry.id == miId; }));
		const TResourcePtr<ResMaterial> mi{ _manager.LoadSync<ResMaterial>(miId) };
		const TResourcePtr<ResMaterial> newRoot{ _manager.TryGet<ResMaterial>(ResourceId{ Guid{ 0xD1, 0x7 } }) };
		ASSERT_TRUE(mi.IsValid());
		ASSERT_TRUE(newRoot.IsValid());
		EXPECT_NE(newRoot.Get(), root.Get());
		EXPECT_EQ(mi->InstanceRoot(), newRoot.Get()) << "旧世代の根を持ち続けた";
	}

	// 根を Hard import していない(壊れた)インスタンスは結び付けに失敗する(FailedSelf。半完成を返さない)。
	TEST_F(CookedMaterialInstanceTest, InstanceWithoutRootImportFailsToLink)
	{
		const TResourcePtr<ResMaterial> root{ LoadParent(Guid{ 0xD1, 0x7 }) };
		ASSERT_TRUE(root.IsValid());
		const ResourceId miId{ RegisterInstance(Guid{ 0x11, 0x24 }, {}) };
		_manager.Load(Span<const ResourceId>{ &miId, 1 })->Wait();
		EXPECT_EQ(_manager.GetState(miId), ResourceState::FailedSelf);
		EXPECT_FALSE(_manager.TryGet<ResMaterial>(miId, LoadPolicy::SelfOnly).IsValid());
	}

	// 動的インスタンスの親に cook 済みのインスタンス: 根 = インスタンスの根、値の出発点と Clear の戻り先 = インスタンスの値。
	TEST_F(CookedMaterialInstanceTest, DynamicInstanceFromCookedInstance)
	{
		const TResourcePtr<ResMaterial> root{ LoadParent(Guid{ 0xD1, 0x7 }) };
		ASSERT_TRUE(root.IsValid());
		const ResourceId miId{ RegisterInstance(Guid{ 0x11, 0x25 }, { Guid{ 0xD1, 0x7 } }) };
		const TResourcePtr<ResMaterial> mi{ _manager.LoadSync<ResMaterial>(miId) };
		ASSERT_TRUE(mi.IsValid());

		ResMaterial dynamic{ ResMaterial::CreateDynamicInstance(mi.Get(), Guid{ 0x11, 0x26 }) };
		EXPECT_EQ(dynamic.DynamicParentId(), (Guid{ 0xD1, 0x7 }));
		float scalar{};
		ASSERT_TRUE(dynamic.GetScalarParameterValue(StringView{ u8"Roughness" }, scalar));
		EXPECT_FLOAT_EQ(scalar, 0.9f);
		EXPECT_TRUE(dynamic.SetScalarParameterValue(StringView{ u8"Roughness" }, 0.1f));
		EXPECT_EQ(dynamic.EffectiveTexture(1), Guid{}) << "インスタンスの明示的な解除を引き継がない";
		EXPECT_TRUE(dynamic.ClearParameterValues());
		ASSERT_TRUE(dynamic.GetScalarParameterValue(StringView{ u8"Roughness" }, scalar));
		EXPECT_FLOAT_EQ(scalar, 0.9f) << "Clear が cook 済みのインスタンスの値ではなく根の値へ戻った";
		EXPECT_EQ(dynamic.EffectiveTexture(0), (Guid{ 0x77, 0x88 }));

		// テクスチャを差し替えてから無効で戻すと、作った元(インスタンス)の値へ戻る(根の値ではない)。明示的な解除も戻る。
		EXPECT_TRUE(dynamic.SetTextureParameterValue(StringView{ u8"Albedo" }, Guid{ 5, 5 }));
		EXPECT_TRUE(dynamic.SetTextureParameterValue(StringView{ u8"Albedo" }, Guid{}));
		EXPECT_EQ(dynamic.EffectiveTexture(0), (Guid{ 0x77, 0x88 })) << "無効で戻したら根のテクスチャになった";
		EXPECT_TRUE(dynamic.SetTextureParameterValue(StringView{ u8"Normal" }, Guid{ 6, 6 }));
		EXPECT_TRUE(dynamic.SetTextureParameterValue(StringView{ u8"Normal" }, Guid{}));
		EXPECT_EQ(dynamic.EffectiveTexture(1), Guid{}) << "インスタンスの明示的な解除へ戻らない";
	}

	// bulk(DXIL)の持ち主は根。インスタンスへの再取得の要求は失敗にする(読み直しても DXIL は戻らない)。根への要求で戻る。
	TEST_F(CookedMaterialInstanceTest, BulkRefetchMustTargetTheRoot)
	{
		const TResourcePtr<ResMaterial> root{ LoadParent(Guid{ 0xD1, 0x7 }) };
		ASSERT_TRUE(root.IsValid());
		const ResourceId miId{ RegisterInstance(Guid{ 0x11, 0x27 }, { Guid{ 0xD1, 0x7 } }) };
		const TResourcePtr<ResMaterial> mi{ _manager.LoadSync<ResMaterial>(miId) };
		ASSERT_TRUE(mi.IsValid());
		const ResourceId rootId{ Guid{ 0xD1, 0x7 } };

		_manager.EvictCpuBulk(rootId);
		EXPECT_FALSE(mi->HasBulkResident()) << "根を退避したのにインスタンスが常駐と答えた";
		EXPECT_TRUE(_manager.EnsureCpuBulk(Span<const ResourceId>{ &miId, 1 })->HasFailures())
			<< "インスタンスへの再取得を成功扱いにした(DXIL は戻らない)";
		_manager.EnsureCpuBulk(Span<const ResourceId>{ &rootId, 1 })->Wait();
		EXPECT_TRUE(mi->HasBulkResident());
		EXPECT_FALSE(mi->PixelShader().empty());
	}
}
