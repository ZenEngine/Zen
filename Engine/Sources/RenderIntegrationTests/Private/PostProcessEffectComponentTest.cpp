#include <ZnRenderIntegration/PostProcess/BloomEffect.h>
#include <ZnRenderIntegration/PostProcess/ExposureEffect.h>
#include <ZnRenderIntegration/PostProcess/DepthOfFieldEffect.h>
#include <ZnRenderIntegration/PostProcess/LocalExposureEffect.h>
#include <ZnRenderIntegration/PostProcess/MotionBlurEffect.h>
#include <ZnRenderer/PostProcess/PostProcessRegistry.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <vector>

// PostProcess Effect コンポーネント(RenderIntegration)の反射経路。
// - Params(Renderer の ZNSTRUCT)がコンポーネントの入れ子 struct フィールドとして反射され、
//   `override_*` のビットフィールドも 1 フラグ = 1 プロパティで見えること(= エディタの行・保存・Prefab 差分の単位)。
// - タグ付き直列化(エディタ保存 / SceneSync と同じ reflection 走査)で、入れ子の Params とフラグが往復すること。
// - DisallowMultiple が schema へ出る印(TypeInfo の flag)が立っていること。
namespace zen::test
{
	namespace
	{
		[[nodiscard]] BinaryReader MakeReader(const BinaryWriter& writer)
		{
			const Span<const std::byte> bytes{ writer.GetData() };
			return BinaryReader{ std::vector<std::byte>{ bytes.data(), bytes.data() + bytes.size() }, 0, 0 };
		}
	}

	TEST(PostProcessEffectComponent, ParamsAreReflectedAsNestedStructWithBitFieldFlags)
	{
		const TypeInfo& effectType{ BloomEffect::StaticTypeInfo() };
		ASSERT_NE(effectType.GetSuper(), nullptr);
		EXPECT_EQ(effectType.GetSuper(), &PostProcessEffectComponent::StaticTypeInfo());
		EXPECT_TRUE(effectType.DeclaresDisallowMultiple());   // 同じ Entity に同じ Effect は 1 個
		EXPECT_FALSE(PostProcessEffectComponent::StaticTypeInfo().DeclaresDisallowMultiple()); // 基底は複数可(別種の Effect を並べる)

		const ReflectedField* params{ effectType.FindField(HashReflectedName(u8"_params")) };
		ASSERT_NE(params, nullptr);
		EXPECT_EQ(params->type.kind, ReflectedKind::Struct);
		ASSERT_EQ(params->type.structType, &BloomParams::StaticTypeInfo());
		EXPECT_TRUE(params->HasSetter()); // SetParams が規約で紐づく(ライブ編集は MarkChanged を通る)

		// Params 側: フラグはビットフィールドの Bool(bitMask != 0)、値は通常のフィールド。
		const TypeInfo& paramsType{ *params->type.structType };
		const ReflectedField* overrideStrength{ paramsType.FindField(HashReflectedName(u8"override_strength")) };
		const ReflectedField* strength{ paramsType.FindField(HashReflectedName(u8"strength")) };
		ASSERT_NE(overrideStrength, nullptr);
		ASSERT_NE(strength, nullptr);
		EXPECT_EQ(overrideStrength->type.kind, ReflectedKind::Bool);
		EXPECT_NE(overrideStrength->type.bitMask, 0);
		EXPECT_EQ(strength->type.kind, ReflectedKind::Float);
		EXPECT_EQ(strength->type.bitMask, 0);
	}

	TEST(PostProcessEffectComponent, TaggedRoundTripPreservesNestedParamsAndFlags)
	{
		BloomEffect source{};
		BloomParams params{};
		params.override_strength = true;   // radius のフラグは立てない
		params.strength = 0.25f;
		params.radius = 0.5f;
		params.karisAverage = false;
		source.SetParams(params);
		source.SetActive(false);

		BinaryWriter writer{};
		SaveTagged(writer, &source, BloomEffect::StaticTypeInfo());

		BloomEffect loaded{};
		{
			BinaryReader reader{ MakeReader(writer) };
			ASSERT_TRUE(LoadTagged(reader, &loaded, BloomEffect::StaticTypeInfo()));
		}
		EXPECT_FALSE(loaded.IsActive());
		EXPECT_TRUE(loaded.Params().override_strength);
		EXPECT_FALSE(loaded.Params().override_radius);
		EXPECT_FLOAT_EQ(loaded.Params().strength, 0.25f);
		EXPECT_FLOAT_EQ(loaded.Params().radius, 0.5f);
		EXPECT_FALSE(loaded.Params().karisAverage);
		EXPECT_EQ(loaded.Params().maxMipCount, BloomParams{}.maxMipCount); // 触っていない値は既定のまま
	}

	TEST(PostProcessEffectComponent, ParamsCopyBetweenComponentAndRendererIsPlainAssignment)
	{
		// Game 側(コンポーネント)と Render 側(パスの引数)は同じ struct = 代入 1 つで渡る。
		// 合成も同じ型どうし(コンポーネントの Params を src に、解決結果を dst に)。
		ExposureEffect effect{};
		ExposureParams edited{};
		edited.override_compensationEV = true;
		edited.compensationEV = 2.0f;
		effect.SetParams(edited);

		ExposureParams resolved{};                                    // 既定値から
		ExposureParams::BlendOverridden(resolved, effect.Params(), 0.5f);
		EXPECT_FLOAT_EQ(resolved.compensationEV, 1.0f);                // フラグの立った項目だけ半分寄る
		EXPECT_FLOAT_EQ(resolved.speedUp, ExposureParams{}.speedUp);   // 立っていない項目は既定のまま
		EXPECT_FALSE(resolved.override_compensationEV);                // dst 側のフラグは変わらない
	}

	// DOF / MotionBlur の Params は ON/OFF を持たず中立値 amount 0(= 積まない)。Effect を付けただけで効くように、
	// コンポーネントの既定は amount 1 を主張する(Volume の縁では amount が連続に立ち上がる)。
	TEST(PostProcessEffectComponent, DepthOfFieldAndMotionBlurEffectsDefaultToAmountOne)
	{
		EXPECT_FALSE(DepthOfFieldParams{}.IsActive());
		EXPECT_FALSE(MotionBlurParams{}.IsActive());

		const DepthOfFieldEffect dof{};
		EXPECT_TRUE(dof.Params().override_amount);
		EXPECT_FLOAT_EQ(dof.Params().amount, 1.0f);
		const MotionBlurEffect motionBlur{};
		EXPECT_TRUE(motionBlur.Params().override_amount);
		EXPECT_FLOAT_EQ(motionBlur.Params().amount, 1.0f);

		DepthOfFieldParams resolved{};
		DepthOfFieldParams::BlendOverridden(resolved, dof.Params(), 0.25f); // Volume の縁(alpha 0.25)
		EXPECT_FLOAT_EQ(resolved.amount, 0.25f);
		EXPECT_TRUE(resolved.IsActive());
	}

	// ローカル露出: Effect を付けただけでは効かない(既定 strength 0。見た目を変える値は明示して主張する)。
	// 入れ子の Params とフラグが保存 → 読み戻しで往復すること。
	TEST(PostProcessEffectComponent, LocalExposureEffectDefaultsToInactiveAndRoundTrips)
	{
		const LocalExposureEffect defaults{};
		EXPECT_FALSE(defaults.Params().override_strength);
		EXPECT_FALSE(defaults.Params().IsActive());
		EXPECT_TRUE(LocalExposureEffect::StaticTypeInfo().DeclaresDisallowMultiple());

		LocalExposureEffect source{};
		LocalExposureParams params{};
		params.override_strength = true; // shadowContrast のフラグは立てない
		params.strength = 0.75f;
		params.shadowContrast = 0.25f;
		params.override_maxDarkenEV = true;
		params.maxDarkenEV = 1.5f;
		source.SetParams(params);

		BinaryWriter writer{};
		SaveTagged(writer, &source, LocalExposureEffect::StaticTypeInfo());
		LocalExposureEffect loaded{};
		{
			BinaryReader reader{ MakeReader(writer) };
			ASSERT_TRUE(LoadTagged(reader, &loaded, LocalExposureEffect::StaticTypeInfo()));
		}
		EXPECT_TRUE(loaded.Params().override_strength);
		EXPECT_FALSE(loaded.Params().override_shadowContrast);
		EXPECT_TRUE(loaded.Params().override_maxDarkenEV);
		EXPECT_FLOAT_EQ(loaded.Params().strength, 0.75f);
		EXPECT_FLOAT_EQ(loaded.Params().shadowContrast, 0.25f);
		EXPECT_FLOAT_EQ(loaded.Params().maxDarkenEV, 1.5f);
		EXPECT_FLOAT_EQ(loaded.Params().highlightContrast, LocalExposureParams{}.highlightContrast); // 触っていない値は既定のまま
	}

	// Effect → 層への書き込み(Binder が呼ぶ口)。登録されていて、ApplyTo が自分の Params を層へ写すこと。
	TEST(PostProcessEffectComponent, LocalExposureEffectAppliesItsParamsToTheLayer)
	{
		RegisterDefaultPostProcessEffects();
		LocalExposureEffect effect{};
		ASSERT_GE(effect.ParamsSlot(), 0);
		EXPECT_EQ(effect.ParamsSlot(), PostProcessRegistry::Get().SlotOf<LocalExposureParams>());

		LocalExposureParams params{};
		params.override_strength = true;
		params.strength = 0.6f;
		params.override_softMix = true;
		params.softMix = 0.3f;
		effect.SetParams(params);

		PostProcessSnapshot layer{};
		layer.Reset();
		effect.ApplyTo(layer);
		EXPECT_TRUE(layer.Get<LocalExposureParams>().override_strength);
		EXPECT_FLOAT_EQ(layer.Get<LocalExposureParams>().strength, 0.6f);
		EXPECT_TRUE(layer.Get<LocalExposureParams>().override_softMix);
		EXPECT_FLOAT_EQ(layer.Get<LocalExposureParams>().softMix, 0.3f);
		EXPECT_FALSE(layer.Get<LocalExposureParams>().override_shadowContrast);
	}
}
