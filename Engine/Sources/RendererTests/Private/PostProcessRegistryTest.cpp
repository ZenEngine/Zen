#include <ZnRenderer/PostProcess/PostProcessRegistry.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/PostProcess/BloomParams.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>

// 登録簿と Snapshot(Docs/Design/PostProcessRegistry.md §4〜§5)。RHI 不要。
// グローバルな登録簿を触るので、各テストの末尾で組み込みの登録へ戻す。
namespace zen::test
{
	namespace
	{
		/** 非 POD メンバ(String)を持つテスト用 Params。Reset / 破棄で漏れないことと、組み込みと同じ経路で通ることを見る。 */
		struct NamedParams final
		{
			ZEN_REFLECT_BODY_VALUE()
			bool override_amount : 1 { false };
			bool override_label : 1 { false };
			float amount{ 0.0f };
			String label{ u8"default" };

			[[nodiscard]] bool IsActive() const noexcept { return amount > 0.0f; }
			static void BlendOverridden(NamedParams& dst, const NamedParams& src, const float alpha) noexcept
			{
				if (src.override_amount) { dst.amount = pp::BlendLinear(dst.amount, src.amount, alpha); }
				if (src.override_label) { dst.label = pp::BlendStep(dst.label, src.label, alpha); }
			}
		};

		ZEN_BEGIN_REFLECT(NamedParams)
			ZEN_REFLECT_BITFIELD(override_amount)
			ZEN_REFLECT_BITFIELD(override_label)
			ZEN_REFLECT_FIELD(amount)
			ZEN_REFLECT_FIELD(label)
		ZEN_END_REFLECT(NamedParams)

		struct RestoreRegistry final
		{
			~RestoreRegistry()
			{
				PostProcessRegistry::Get().ResetForTests();
				RegisterDefaultPostProcessEffects();
			}
		};
	}

	TEST(PostProcessRegistry, RegistersOnceAndAssignsAlignedSlots)
	{
		RestoreRegistry restore{};
		PostProcessRegistry& registry{ PostProcessRegistry::Get() };
		registry.ResetForTests();
		EXPECT_EQ(registry.SlotOf<BloomParams>(), -1);

		registry.Register<BloomParams>();
		registry.Register<ExposureParams>();
		registry.Register<BloomParams>(); // 同型の再登録は no-op
		ASSERT_EQ(registry.Effects().size(), 2u);
		EXPECT_EQ(registry.SlotOf<BloomParams>(), 0);
		EXPECT_EQ(registry.SlotOf<ExposureParams>(), 1);
		EXPECT_EQ(registry.SlotOf<NamedParams>(), -1);
		EXPECT_EQ(registry.Effects()[1].offset % 16u, 0u); // 各 slot は 16 バイト整列
		EXPECT_GE(registry.TotalBytes(), registry.Effects()[1].offset + sizeof(ExposureParams));
	}

	TEST(PostProcessSnapshot, ResetGivesDefaultsAndBlendMovesOnlyOverriddenFields)
	{
		RestoreRegistry restore{};
		PostProcessRegistry& registry{ PostProcessRegistry::Get() };
		registry.ResetForTests();
		registry.Register<BloomParams>();
		registry.Register<NamedParams>();

		PostProcessSnapshot resolved{};
		EXPECT_FALSE(resolved.IsValid());
		EXPECT_EQ(resolved.TryGet<BloomParams>(), nullptr);
		resolved.Reset();
		ASSERT_TRUE(resolved.IsValid());
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, BloomParams{}.strength);
		EXPECT_EQ(resolved.Get<NamedParams>().label, String{ u8"default" });
		EXPECT_EQ(resolved.TryGet<ExposureParams>(), nullptr); // 未登録

		// レイヤ: strength だけ Override して 0.5 で重ねる。radius と label は動かない。
		BloomParams layerBloom{};
		layerBloom.override_strength = true;
		layerBloom.strength = 1.0f;
		layerBloom.radius = 0.1f;
		resolved.Blend(registry.SlotOf<BloomParams>(), &layerBloom, 0.5f);
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, 0.5f * (BloomParams{}.strength + 1.0f));
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().radius, BloomParams{}.radius);
		EXPECT_FALSE(resolved.Get<BloomParams>().override_strength); // 解決結果側のフラグは変わらない

		// 非 POD: label を段差で差し替え。Reset で既定に戻る(String の破棄と再構築が漏れない = ASan / leak 検出はランナー任せ)。
		NamedParams layerNamed{};
		layerNamed.override_label = true;
		layerNamed.label = String{ u8"cave" };
		resolved.Blend(registry.SlotOf<NamedParams>(), &layerNamed, 1.0f);
		EXPECT_EQ(resolved.Get<NamedParams>().label, String{ u8"cave" });
		resolved.Reset();
		EXPECT_EQ(resolved.Get<NamedParams>().label, String{ u8"default" });
	}

	TEST(PostProcessSnapshot, BlendAllAppliesLayersInOrder)
	{
		RestoreRegistry restore{};
		PostProcessRegistry& registry{ PostProcessRegistry::Get() };
		registry.ResetForTests();
		registry.Register<BloomParams>();

		// PostProcessVolume.md §6 の例: 基底 0 → A: 値 1・α0.5 → B: 値 0・α0.5 = 0.25(重みの正規化ではなく逐次補間)。
		PostProcessSnapshot base{}; base.Reset();
		base.Edit<BloomParams>([](BloomParams& b) { b.override_strength = true; b.strength = 0.0f; });
		PostProcessSnapshot a{}; a.Reset();
		a.Edit<BloomParams>([](BloomParams& b) { b.override_strength = true; b.strength = 1.0f; });
		PostProcessSnapshot b{}; b.Reset();
		b.Edit<BloomParams>([](BloomParams& p) { p.override_strength = true; p.strength = 0.0f; });

		PostProcessSnapshot resolved{}; resolved.Reset();
		resolved.BlendAll(base, 1.0f);
		resolved.BlendAll(a, 0.5f);
		resolved.BlendAll(b, 0.5f);
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, 0.25f);

		// 毎回 Reset から: 前フレームの結果を引きずらない。
		resolved.Reset();
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, BloomParams{}.strength);

		// フラグの立っていない基底は no-op。
		PostProcessSnapshot empty{}; empty.Reset();
		resolved.BlendAll(empty, 1.0f);
		EXPECT_FLOAT_EQ(resolved.Get<BloomParams>().strength, BloomParams{}.strength);
	}

	TEST(PostProcessSnapshot, DefaultsHoldBuiltInEffects)
	{
		// Defaults() は組み込みを自分で登録して既定値を構築する(RenderSystem を通らないミニ view / テストのフォールバック)。
		const PostProcessSnapshot& defaults{ PostProcessSnapshot::Defaults() };
		ASSERT_TRUE(defaults.IsValid());
		EXPECT_FLOAT_EQ(defaults.Get<BloomParams>().strength, BloomParams{}.strength);
		EXPECT_EQ(defaults.Get<ExposureParams>().mode, ExposureMode::Auto);
		EXPECT_TRUE(defaults.Get<BloomParams>().IsActive());
	}
}
