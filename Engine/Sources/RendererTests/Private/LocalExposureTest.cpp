#include <ZnRenderer/PostProcess/LocalExposureMath.h>
#include <ZnRenderer/PostProcess/LocalExposureParams.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/PostProcessRegistry.h>
#include <ZnRenderer/PostProcess/PostProcessResolve.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/PostProcess/PostProcessVolumeFeature.h>
#include <ZnRenderer/LightUnits.h>
#include "TestCVars.h"
#include <gtest/gtest.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

// ローカル露出の式と設定値の検証(CPU)。GPU のグリッドと Tonemap の適用は同じ式(LocalExposureMath.h)を基準に比べる。
// 設計: Docs/Design/LocalExposureImplementationPlan.md D1 / D2 / D5。
namespace zen::test
{
	namespace
	{
		[[nodiscard]] LocalExposureParams ActiveParams()
		{
			LocalExposureParams params{};
			params.strength = 1.0f;
			return params;
		}
	}

	// ピボットは「いまの全体露出が中間とみなすシーン輝度」。露出補正だけを変えても動かない
	// (補正は最終倍率に入っているので、足し戻さないと補正 EV ぶんピボットがずれて局所の補正量が変わる)。
	TEST(LocalExposureMath, PivotIgnoresExposureCompensation)
	{
		ExposureParams exposure{};
		exposure.mode = ExposureMode::Manual;
		exposure.manualEV100 = 12.0f;
		const float pivot{ localexposure::Pivot(exposure.middleGray, exposure.ManualExposure(), exposure.compensationEV) };
		// 補正なし: ピボットの輝度に露出を掛けると middleGray。
		EXPECT_NEAR(std::exp2(pivot) * exposure.ManualExposure(), exposure.middleGray, 1.0e-5f);

		for (const float compensation : { -2.0f, 0.5f, 3.0f })
		{
			exposure.compensationEV = compensation;
			EXPECT_NEAR(localexposure::Pivot(exposure.middleGray, exposure.ManualExposure(), exposure.compensationEV), pivot, 1.0e-4f)
				<< "compensationEV=" << compensation;
		}
	}

	// シーンを k 倍・露出を 1/k 倍しても、画素の相対 log 輝度(= 補正量の入力)は変わらない。
	TEST(LocalExposureMath, RelativeLuminanceIsInvariantToSceneScale)
	{
		const float middleGray{ kMiddleGray };
		const float exposure{ 0.37f };
		const float luminance{ 2.5f };
		const float reference{ localexposure::RelativeLogLuminance(luminance, localexposure::Pivot(middleGray, exposure, 0.0f)) };
		for (const float k : { 0.001f, 8.0f, 4096.0f })
		{
			const float scaled{ localexposure::RelativeLogLuminance(luminance * k, localexposure::Pivot(middleGray, exposure / k, 0.0f)) };
			EXPECT_NEAR(scaled, reference, 1.0e-4f) << "k=" << k;
		}
	}

	// F は原点を通り、傾きは s から h へ連続に移り、s, h ∈ [0, 1] で単調。
	TEST(LocalExposureMath, BaseCurveIsMonotonicWithContinuousSlope)
	{
		EXPECT_FLOAT_EQ(localexposure::SlopeIntegral(0.0f), 0.0f);
		// 式そのものの固定(別の滑らかな遷移へ変えると落ちる): I(x) = w (2 t³ − t⁴ − 3/16)、t = (x + w) / 2w、w = 1。
		EXPECT_FLOAT_EQ(localexposure::SlopeIntegral(-0.5f), -0.16015625f);
		EXPECT_FLOAT_EQ(localexposure::SlopeIntegral(0.5f), 0.33984375f);
		EXPECT_FLOAT_EQ(localexposure::SlopeIntegral(-1.0f), -0.1875f);
		EXPECT_FLOAT_EQ(localexposure::SlopeIntegral(1.0f), 0.8125f);
		const float pairs[][2]{ { 0.5f, 0.5f }, { 0.2f, 0.9f }, { 1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, 0.0f } };
		constexpr float kStep{ 1.0f / 64.0f };
		for (const auto& pair : pairs)
		{
			const float s{ pair[0] };
			const float h{ pair[1] };
			EXPECT_NEAR(localexposure::BaseCurve(0.0f, s, h), 0.0f, 1.0e-6f);
			float previousValue{ localexposure::BaseCurve(-6.0f, s, h) };
			float previousSlope{ s };
			for (float b{ -6.0f + kStep }; b <= 6.0f; b += kStep)
			{
				const float value{ localexposure::BaseCurve(b, s, h) };
				const float slope{ (value - previousValue) / kStep };
				EXPECT_GE(value, previousValue - 1.0e-5f) << "s=" << s << " h=" << h << " b=" << b;
				// 傾きは [min(s,h), max(s,h)] に収まり、1 ステップで飛ばない(区分式 c(b)·b だと遷移の途中で範囲を外れる)。
				EXPECT_GE(slope, std::min(s, h) - 1.0e-3f) << "s=" << s << " h=" << h << " b=" << b;
				EXPECT_LE(slope, std::max(s, h) + 1.0e-3f) << "s=" << s << " h=" << h << " b=" << b;
				EXPECT_LE(std::fabs(slope - previousSlope), 0.05f) << "s=" << s << " h=" << h << " b=" << b;
				previousValue = value;
				previousSlope = slope;
			}
			// 遷移の外では直線(傾き s / h)。
			EXPECT_NEAR(localexposure::BaseCurve(-5.0f, s, h) - localexposure::BaseCurve(-4.0f, s, h), -s, 1.0e-5f);
			EXPECT_NEAR(localexposure::BaseCurve(5.0f, s, h) - localexposure::BaseCurve(4.0f, s, h), h, 1.0e-5f);
		}
	}

	// 暗い base は持ち上がり、明るい base は抑えられ、ピボットでは動かない。上限で頭打ちになる。
	TEST(LocalExposureMath, DeltaEvDirectionAndClamp)
	{
		LocalExposureParams params{ ActiveParams() };
		EXPECT_GT(localexposure::DeltaEv(-3.0f, params), 0.0f);
		EXPECT_LT(localexposure::DeltaEv(3.0f, params), 0.0f);
		EXPECT_NEAR(localexposure::DeltaEv(0.0f, params), 0.0f, 1.0e-6f);

		// s = h = 0.5 の遷移の外: F(b) - b = -0.5 b。b = -3 → +1.5 EV。
		EXPECT_NEAR(localexposure::DeltaEv(-3.0f, params), 1.5f, 1.0e-5f);
		// 上限(既定 ±2 EV)。
		EXPECT_FLOAT_EQ(localexposure::DeltaEv(-10.0f, params), params.maxBrightenEV);
		EXPECT_FLOAT_EQ(localexposure::DeltaEv(10.0f, params), -params.maxDarkenEV);
		params.maxBrightenEV = 0.25f;
		params.maxDarkenEV = 0.75f;
		EXPECT_FLOAT_EQ(localexposure::DeltaEv(-10.0f, params), 0.25f);
		EXPECT_FLOAT_EQ(localexposure::DeltaEv(10.0f, params), -0.75f);

		// strength は補正量に線形。
		params = ActiveParams();
		params.strength = 0.25f;
		EXPECT_NEAR(localexposure::DeltaEv(-3.0f, params), 0.375f, 1.0e-5f);
	}

	// strength 0 と両 contrast 1 は恒等(パスを積まない条件と、式そのものの両方)。
	TEST(LocalExposureMath, NeutralSettingsAreIdentity)
	{
		LocalExposureParams params{};
		EXPECT_FALSE(params.IsActive()); // 既定 = strength 0
		for (const float b : { -8.0f, -0.5f, 0.0f, 0.5f, 8.0f })
		{
			EXPECT_FLOAT_EQ(localexposure::DeltaEv(b, params), 0.0f);
		}
		params.strength = 1.0f;
		EXPECT_TRUE(params.IsActive());
		params.shadowContrast = 1.0f;
		params.highlightContrast = 1.0f;
		EXPECT_FALSE(params.IsActive());
		for (const float b : { -8.0f, -0.5f, 0.0f, 0.5f, 8.0f })
		{
			EXPECT_NEAR(localexposure::DeltaEv(b, params), 0.0f, 1.0e-6f);
		}
	}

	// 統計の無い場所は補正しない。edge だけ空なら広域 base を使う(b = r へ倒すと、情報が無いのに補正が掛かる)。
	TEST(LocalExposureMath, EmptyBaseMeansNoCorrection)
	{
		for (const float softMix : { 0.0f, 0.5f, 1.0f })
		{
			const localexposure::BaseSample both{ localexposure::MixBase(-4.0f, 1.0f, -2.0f, 1.0f, softMix) };
			EXPECT_TRUE(both.hasBase);
			EXPECT_FLOAT_EQ(both.base, -4.0f + 2.0f * softMix);

			const localexposure::BaseSample edgeEmpty{ localexposure::MixBase(123.0f, 0.0f, -2.0f, 1.0f, softMix) };
			EXPECT_TRUE(edgeEmpty.hasBase);
			EXPECT_FLOAT_EQ(edgeEmpty.base, -2.0f) << "softMix=" << softMix;

			const localexposure::BaseSample empty{ localexposure::MixBase(123.0f, 0.0f, 456.0f, 0.0f, softMix) };
			EXPECT_FALSE(empty.hasBase) << "softMix=" << softMix;
		}
	}

	TEST(LocalExposureParams, SanitizedClampsRangeAndResetsNonFinite)
	{
		const LocalExposureParams defaults{};
		LocalExposureParams params{};
		params.strength = 2.0f;                                             // 有限な範囲外 → 上限
		params.shadowContrast = -1.0f;                                      // → 下限
		params.highlightContrast = std::numeric_limits<float>::quiet_NaN(); // 非有限 → 既定
		params.maxBrightenEV = std::numeric_limits<float>::infinity();      // 非有限 → 既定(上限ではない)
		params.maxDarkenEV = 100.0f;
		params.softMix = -std::numeric_limits<float>::infinity();
		const LocalExposureParams sanitized{ params.Sanitized() };
		EXPECT_FLOAT_EQ(sanitized.strength, 1.0f);
		EXPECT_FLOAT_EQ(sanitized.shadowContrast, 0.0f);
		EXPECT_FLOAT_EQ(sanitized.highlightContrast, defaults.highlightContrast);
		EXPECT_FLOAT_EQ(sanitized.maxBrightenEV, defaults.maxBrightenEV);
		EXPECT_FLOAT_EQ(sanitized.maxDarkenEV, LocalExposureParams::kMaxLimitEV);
		EXPECT_FLOAT_EQ(sanitized.softMix, defaults.softMix);

		// 範囲内はそのまま。
		LocalExposureParams valid{};
		valid.strength = 0.3f;
		valid.softMix = 0.7f;
		EXPECT_FLOAT_EQ(valid.Sanitized().strength, 0.3f);
		EXPECT_FLOAT_EQ(valid.Sanitized().softMix, 0.7f);
	}

	// 6 項目それぞれ: フラグなしでは動かず、その項目のフラグだけ立てるとその項目だけが半分寄る。
	TEST(LocalExposureParams, BlendsOnlyOverriddenFields)
	{
		// src は全項目を dst(既定)と違う値にする(同じ値だと、フラグを無視する壊れ方を見逃す)。
		LocalExposureParams values{};
		values.strength = 1.0f;
		values.shadowContrast = 0.0f;
		values.highlightContrast = 1.0f;
		values.maxBrightenEV = 4.0f;
		values.maxDarkenEV = 6.0f;
		values.softMix = 1.0f;
		const LocalExposureParams defaults{};
		const auto fields = [](const LocalExposureParams& p)
		{
			return std::array<float, 6>{ p.strength, p.shadowContrast, p.highlightContrast, p.maxBrightenEV, p.maxDarkenEV, p.softMix };
		};

		LocalExposureParams untouched{};
		LocalExposureParams::BlendOverridden(untouched, values, 1.0f); // フラグなし = 何も変わらない
		EXPECT_EQ(fields(untouched), fields(defaults));

		for (size_t field{ 0 }; field < 6; ++field)
		{
			LocalExposureParams src{ values };
			src.override_strength = field == 0;
			src.override_shadowContrast = field == 1;
			src.override_highlightContrast = field == 2;
			src.override_maxBrightenEV = field == 3;
			src.override_maxDarkenEV = field == 4;
			src.override_softMix = field == 5;
			LocalExposureParams dst{};
			LocalExposureParams::BlendOverridden(dst, src, 0.5f);
			const std::array<float, 6> result{ fields(dst) };
			for (size_t other{ 0 }; other < 6; ++other)
			{
				const float expected{ other == field ? 0.5f * (fields(defaults)[other] + fields(values)[other]) : fields(defaults)[other] };
				EXPECT_FLOAT_EQ(result[other], expected) << "override=" << field << " field=" << other;
			}
			EXPECT_FALSE(dst.override_strength); // dst 側のフラグは変えない
			EXPECT_FALSE(dst.override_softMix);
		}
	}

	// 下位の層が巨大な有限値でも、上位の層が重み 1 で上書きすれば上位の値になる
	// (1e8 + (1 - 1e8) * 1 は単精度の桁落ちで 0 になる。補間の前に範囲へ寄せる)。
	TEST(LocalExposureParams, HugeFiniteLayerDoesNotCancelTheOverride)
	{
		LocalExposureParams dst{};
		dst.strength = 1.0e8f;
		dst.maxBrightenEV = -1.0e30f;
		LocalExposureParams upper{};
		upper.override_strength = true;
		upper.strength = 1.0f;
		upper.override_maxBrightenEV = true;
		upper.maxBrightenEV = 3.0f;
		LocalExposureParams::BlendOverridden(dst, upper, 1.0f);
		EXPECT_FLOAT_EQ(dst.strength, 1.0f);
		EXPECT_FLOAT_EQ(dst.maxBrightenEV, 3.0f);
	}

	// 登録と解決の結線: Volume の重なり(Priority 順の逐次補間)→ カメラ層が勝つ。
	TEST(LocalExposureParams, ResolvesThroughVolumesAndCameraLayer)
	{
		RegisterDefaultPostProcessEffects();
		ASSERT_GE(PostProcessRegistry::Get().SlotOf<LocalExposureParams>(), 0);

		const auto globalVolume = [](const int32_t priority, const float weight)
		{
			PostProcessVolumeDesc desc{};
			desc.global = true;
			desc.priority = priority;
			desc.weight = weight;
			return desc;
		};
		const auto addEffect = [](PostProcessVolumeFeature& feature, const uint64_t entity, const float strength)
		{
			feature.AddEffectRef(entity);
			feature.LayerFor(entity).Edit<LocalExposureParams>([strength](LocalExposureParams& p) { p.override_strength = true; p.strength = strength; });
		};

		PostProcessVolumeFeature feature{};
		feature.UpsertVolume(1, globalVolume(0, 0.5f));
		addEffect(feature, 1, 1.0f);
		feature.UpsertVolume(2, globalVolume(1, 0.5f));
		addEffect(feature, 2, 0.0f);

		PostProcessResolveInputs inputs{};
		inputs.scene = &feature;
		PostProcessSnapshot resolved{};
		ResolvePostProcess(inputs, resolved);
		// 既定 0 → A(1, α0.5) = 0.5 → B(0, α0.5) = 0.25。
		EXPECT_FLOAT_EQ(resolved.Get<LocalExposureParams>().strength, 0.25f);
		EXPECT_FLOAT_EQ(resolved.Get<LocalExposureParams>().shadowContrast, LocalExposureParams{}.shadowContrast); // 誰も主張しない項目

		feature.UpsertCamera(7, 1.0f);
		addEffect(feature, 7, 0.75f);
		inputs.cameraEntityRaw = 7;
		ResolvePostProcess(inputs, resolved);
		EXPECT_FLOAT_EQ(resolved.Get<LocalExposureParams>().strength, 0.75f);
	}

	// r.LocalExposure: 0 = strength 0 / 1 = 設定のまま / 2 = strength 1(他の値は設定のまま)。
	TEST(LocalExposureParams, DevelopmentCVarOverridesStrengthOnly)
	{
		RegisterDefaultPostProcessEffects();
		PostProcessSnapshot resolved{};
		const auto reset = [&resolved]()
		{
			resolved.Reset();
			resolved.Edit<LocalExposureParams>([](LocalExposureParams& p) { p.strength = 0.4f; p.shadowContrast = 0.2f; });
		};
		ScopedCVars cvars{};

		reset();
		(void)cvars.Set(u8"r.LocalExposure", u8"1");
		ApplyDevelopmentPostProcessOverrides(resolved);
		EXPECT_FLOAT_EQ(resolved.Get<LocalExposureParams>().strength, 0.4f);

		reset();
		(void)cvars.Set(u8"r.LocalExposure", u8"0");
		ApplyDevelopmentPostProcessOverrides(resolved);
		EXPECT_FLOAT_EQ(resolved.Get<LocalExposureParams>().strength, 0.0f);
		EXPECT_FALSE(resolved.Get<LocalExposureParams>().IsActive());

		reset();
		(void)cvars.Set(u8"r.LocalExposure", u8"2");
		ApplyDevelopmentPostProcessOverrides(resolved);
		EXPECT_FLOAT_EQ(resolved.Get<LocalExposureParams>().strength, 1.0f);
		EXPECT_FLOAT_EQ(resolved.Get<LocalExposureParams>().shadowContrast, 0.2f);
	}

	// 下位の層が非有限でも、上位の層が重み 1 で上書きすれば上位の値になる(BlendLinear は current が NaN だと NaN を残す)。
	// 非有限の src は「その項目を主張しない」と同じ。
	TEST(LocalExposureParams, NonFiniteLayerDoesNotPoisonTheBlend)
	{
		LocalExposureParams dst{};
		dst.strength = std::numeric_limits<float>::quiet_NaN();
		LocalExposureParams upper{};
		upper.override_strength = true;
		upper.strength = 1.0f;
		LocalExposureParams::BlendOverridden(dst, upper, 1.0f);
		EXPECT_FLOAT_EQ(dst.strength, 1.0f);

		LocalExposureParams bad{};
		bad.override_strength = true;
		bad.strength = std::numeric_limits<float>::infinity();
		LocalExposureParams::BlendOverridden(dst, bad, 1.0f);
		EXPECT_FLOAT_EQ(dst.strength, 1.0f);
	}

	// サイズの固定: フラグ(6 bit = 1B)+ pad3 + 4B×6。
	TEST(LocalExposureParams, Layout)
	{
		EXPECT_EQ(sizeof(LocalExposureParams), 28u);
	}
}
