#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include "TestAmbientLightingHarness.h"
#include "TestImageAnalysis.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

// 反射プローブの合成(SceneLighting.EvaluateAmbientIbl)の関数単体テスト。プローブレコード・一様なキューブ・一様な SH を
// 手で置き、標本(位置・法線・反射方向・粗さ・GI の重み・空可視率)の並びを compute で評価する(キャプチャもシーンも使わない。
// ハーネスは TestAmbientLightingHarness.h)。
//   1. 敵対的な掃引(面ちょうど・角・軸平行の反射・粗さ 0/1 …)で NaN / Inf / 負値が出ない
//   2. 値: 内側 = プローブ、外側 = 空、入れ子 = 小さい方、GI ボリュームの効いている分は拡散を上書きしない、空可視率は空だけに掛かる
//   3. 影響の境界(フェード)を横切る走査線に段・逆転・傾きの折れ(マッハバンド)が無い
namespace zen::test
{
	namespace
	{
		/** 合成の順(サイズの大きい順)に並べた検証用のプローブ群。 */
		[[nodiscard]] std::vector<ProbeSpec> MakeProbeSet()
		{
			std::vector<ProbeSpec> probes{};
			ProbeSpec big{};
			big.halfExtents[0] = 4.0f; big.halfExtents[1] = 3.0f; big.halfExtents[2] = 4.0f;
			big.specular = 1.0f;
			big.irradiance = 0.5f;
			probes.push_back(big);
			ProbeSpec sphere{};
			sphere.box = false;
			sphere.center[0] = 10.0f;
			sphere.radius = 3.0f;
			sphere.specular = 2.0f;
			sphere.irradiance = 1.0f;
			probes.push_back(sphere);
			ProbeSpec rotated{};
			rotated.center[2] = 10.0f;
			rotated.halfExtents[0] = 2.0f; rotated.halfExtents[1] = 2.0f; rotated.halfExtents[2] = 2.0f;
			rotated.yawRadians = Math::Pi / 6.0f;
			rotated.transition = 0.5f;
			rotated.specular = 4.0f;
			rotated.irradiance = 2.0f;
			probes.push_back(rotated);
			ProbeSpec nested{}; // big の内側に入れ子(後勝ち = 小さい方が上)
			nested.halfExtents[0] = 1.0f; nested.halfExtents[1] = 1.0f; nested.halfExtents[2] = 1.0f;
			nested.transition = 0.25f;
			nested.specular = 3.0f;
			nested.irradiance = 1.5f;
			probes.push_back(nested);
			return probes;
		}
	}

	TEST(ReflectionProbeComposition, AdversarialSweepIsFiniteAndNonNegative)
	{
		AmbientLightingHarness harness{};
		const HarnessInit init{ harness.Init() };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.AmbientLightingTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		const std::vector<ProbeSpec> probes{ MakeProbeSet() };
		// 位置: 各プローブの中心・面ちょうど・面のすぐ内側/外側・角・フェードの内端・遠方。
		std::vector<std::array<float, 3>> positions{};
		for (const ProbeSpec& p : probes)
		{
			const float h[3]{ p.box ? p.halfExtents[0] : p.radius, p.box ? p.halfExtents[1] : p.radius, p.box ? p.halfExtents[2] : p.radius };
			// プローブローカル(箱の基底 = Y 軸回り yaw。レコードの basisRight/Up/Forward と同じ)→ ワールド。
			const float c{ std::cos(p.yawRadians) };
			const float sn{ std::sin(p.yawRadians) };
			const auto toWorld = [&](const float lx, const float ly, const float lz)
			{
				return std::array<float, 3>{ p.center[0] + c * lx + sn * lz, p.center[1] + ly, p.center[2] - sn * lx + c * lz };
			};
			positions.push_back(toWorld(0.0f, 0.0f, 0.0f));
			for (uint32_t axis = 0; axis < 3; ++axis)
			{
				for (const float sign : { -1.0f, 1.0f })
				{
					for (const float inset : { 0.0f, 1.0e-4f, -1.0e-4f, p.transition, 0.5f * p.transition })
					{
						float local[3]{ 0.0f, 0.0f, 0.0f };
						local[axis] = sign * (h[axis] - inset);
						positions.push_back(toWorld(local[0], local[1], local[2]));
					}
				}
			}
			positions.push_back(toWorld(h[0], h[1], h[2]));         // 角
			positions.push_back(toWorld(-h[0], h[1], -h[2]));
			positions.push_back(toWorld(h[0] * 0.999f, -h[1] * 0.999f, h[2] * 0.999f));
		}
		positions.push_back({ 100.0f, 0.0f, 0.0f }); // どのプローブの外
		// 反射方向: 軸 6・辺の対角 12・体の対角 8・ほぼ軸平行(成分 1e-7)。面ちょうどで面に平行な反射 = 0/0 の候補。
		std::vector<std::array<float, 3>> directions{};
		for (int32_t x = -1; x <= 1; ++x)
		{
			for (int32_t y = -1; y <= 1; ++y)
			{
				for (int32_t z = -1; z <= 1; ++z)
				{
					if (x == 0 && y == 0 && z == 0) { continue; }
					directions.push_back({ static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) });
				}
			}
		}
		directions.push_back({ 1.0f, 1.0e-7f, 0.0f });
		directions.push_back({ 0.0f, -1.0e-7f, 1.0f });
		std::vector<AmbientSample> samples{};
		for (const auto& p : positions)
		{
			for (const auto& d : directions)
			{
				for (const float roughness : { 0.0f, 0.5f, 1.0f })
				{
					for (const float gi : { 0.0f, 1.0f })
					{
						for (const float skyVis : { 0.0f, 1.0f })
						{
							samples.push_back(MakeAmbientSample(p[0], p[1], p[2], d[0], d[1], d[2], roughness, gi, skyVis));
						}
					}
				}
			}
		}
		const std::vector<AmbientResult> results{ harness.EvaluateProbes(probes, samples, 0.1f, 0.2f) };
		const float* values{ reinterpret_cast<const float*>(results.data()) };
		const size_t valueCount{ results.size() * 8 };
		const uint32_t nonFinite{ CountNonFinite(values, valueCount) };
		const uint32_t negative{ CountNegative(values, valueCount) };
		std::printf("[probe sweep] 標本 %zu / NaN・Inf %u / 負値 %u\n", samples.size(), nonFinite, negative);
		EXPECT_EQ(nonFinite, 0u) << "反射プローブの合成が NaN / Inf を出した(面ちょうど・軸平行の反射のゼロ除算?)";
		EXPECT_EQ(negative, 0u) << "反射プローブの合成が負の放射輝度を出した";
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	TEST(ReflectionProbeComposition, ProbeValuesNestingAndGiVolumeWeight)
	{
		AmbientLightingHarness harness{};
		const HarnessInit init{ harness.Init() };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.AmbientLightingTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		const std::vector<ProbeSpec> probes{ MakeProbeSet() };
		constexpr float kSkyIrr{ 0.1f };
		constexpr float kSkySpec{ 0.2f };
		const std::vector<AmbientSample> samples{
			MakeAmbientSample(2.5f, 0.0f, 0.0f, 0, 1, 0),                    // 0: big の内側(small の外)
			MakeAmbientSample(2.5f, 0.0f, 0.0f, 0, 1, 0, 0.5f, 1.0f),        // 1: 同、GI ボリュームが全面に効く
			MakeAmbientSample(2.5f, 0.0f, 0.0f, 0, 1, 0, 0.5f, 0.5f),        // 2: 同、GI 半分
			MakeAmbientSample(2.5f, 0.0f, 0.0f, 0, 1, 0, 0.5f, 0.0f, 0.0f),  // 3: 同、空可視率 0(プローブには掛けない)
			MakeAmbientSample(0.0f, 0.0f, 0.0f, 0, 1, 0),                    // 4: small の中心(入れ子 = 小さい方)
			MakeAmbientSample(100.0f, 0.0f, 0.0f, 0, 1, 0),                  // 5: 外側 = 空
			MakeAmbientSample(100.0f, 0.0f, 0.0f, 0, 1, 0, 0.5f, 0.0f, 0.0f),// 6: 外側・空可視率 0 = 空の鏡面も 0
			MakeAmbientSample(10.0f, 0.0f, 0.0f, 1, 0, 0),                   // 7: 球の中心
			MakeAmbientSample(0.0f, 0.0f, 10.0f, 1, 0, 0),                   // 8: 回転した箱の中心
		};
		const std::vector<AmbientResult> r{ harness.EvaluateProbes(probes, samples, kSkyIrr, kSkySpec) };
		constexpr float kTol{ 2.0e-3f };
		const auto expect = [&](const size_t i, const float irr, const float spec, const char* what)
		{
			EXPECT_NEAR(r[i].first[0], irr, kTol) << what << "(拡散)";
			EXPECT_NEAR(r[i].second[0], spec, kTol) << what << "(鏡面)";
		};
		expect(0, 0.5f, 1.0f, "内側 = プローブの値");
		expect(1, kSkyIrr, 1.0f, "GI ボリュームが効く分の拡散は反射プローブの SH で上書きしない(鏡面は上書き)");
		expect(2, 0.5f * (kSkyIrr + 0.5f), 1.0f, "GI 半分 = 拡散も半分だけ上書き");
		expect(3, 0.5f, 1.0f, "空可視率はプローブ(シーンを焼いた値)に掛けない");
		expect(4, 1.5f, 3.0f, "入れ子は小さい方(後勝ち)");
		expect(5, kSkyIrr, kSkySpec, "どのプローブの外 = 空");
		expect(6, kSkyIrr, 0.0f, "空可視率 0 = 空の鏡面は 0");
		expect(7, 1.0f, 2.0f, "球のプローブの内側");
		expect(8, 2.0f, 4.0f, "回転した箱のプローブの内側");
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	TEST(ReflectionProbeComposition, InfluenceFadeHasNoStepsReversalsOrKinks)
	{
		AmbientLightingHarness harness{};
		const HarnessInit init{ harness.Init() };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.AmbientLightingTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		// 影響の境界(フェード幅 1m)を横切る走査線。合成後の鏡面はプローブ(1.0)→ 空(0.2)へ連続・単調に変わり、フェードの
		// 両端で傾きが折れない(折れると明るさの傾きの不連続 = マッハバンドとして縁に明暗の筋が見える)。箱と球の両方。
		constexpr uint32_t kSteps{ 241 };
		constexpr float kSkySpec{ 0.2f };
		struct Case final { const char* name; ProbeSpec probe; float start; float end; };
		ProbeSpec box{};
		box.halfExtents[0] = 4.0f; box.halfExtents[1] = 3.0f; box.halfExtents[2] = 4.0f;
		ProbeSpec sphere{};
		sphere.box = false;
		sphere.radius = 4.0f;
		const Case cases[]{ { "箱", box, 2.0f, 5.0f }, { "球", sphere, 2.0f, 5.0f } };
		for (const Case& c : cases)
		{
			std::vector<AmbientSample> samples{};
			for (uint32_t i = 0; i < kSteps; ++i)
			{
				const float x{ c.start + (c.end - c.start) * static_cast<float>(i) / static_cast<float>(kSteps - 1) };
				samples.push_back(MakeAmbientSample(x, 0.0f, 0.0f, 0, 1, 0));
			}
			const std::vector<AmbientResult> r{ harness.EvaluateProbes({ c.probe }, samples, 0.1f, kSkySpec) };
			EXPECT_EQ(CountNonFinite(reinterpret_cast<const float*>(r.data()), r.size() * 8), 0u) << c.name << ": NaN / Inf"; // 滑らかさより先に見る
			std::vector<float> profile{};
			for (const AmbientResult& v : r) { profile.push_back(v.second[0]); }
			const ScanlineSmoothness s{ MeasureScanline(profile, -1, 1.0e-4f) };
			// 物差し: フェードを線形に分けたときの 1 歩の変化(0.8 / (1m / 歩幅))。
			const float linearStep{ (1.0f - kSkySpec) * (c.end - c.start) / static_cast<float>(kSteps - 1) };
			std::printf("[probe fade] %s: 最大の段 %.5f / 線形の 1 歩 %.5f / 最大の折れ %.6f(折れ/段 = %.3f)/ 逆転 %u\n",
				c.name, s.maxStep, linearStep, s.maxKink, s.maxKink / (std::max)(s.maxStep, 1.0e-9f), s.reversals);
			EXPECT_NEAR(profile.front(), 1.0f, 2.0e-3f) << c.name << ": 内側 = プローブの値";
			EXPECT_NEAR(profile.back(), kSkySpec, 2.0e-3f) << c.name << ": 外側 = 空";
			ASSERT_EQ(s.nonFinite, 0u) << c.name << ": 走査線に NaN / Inf(以下の量は当てにならない)";
			EXPECT_EQ(s.reversals, 0u) << c.name << ": フェードが単調でない";
			EXPECT_LT(s.maxStep, 2.0f * linearStep) << c.name << ": フェードに段がある(C0 の不連続)";
			// 傾きの折れ: 線形のフェードは両端で 1 歩ぶん折れる(折れ/段 ≈ 1)。滑らかな重み(C1)なら歩幅に比例して小さい。
			EXPECT_LT(s.maxKink, 0.25f * s.maxStep) << c.name << ": フェードの端で傾きが折れる(マッハバンドの原因)";
		}
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	TEST(ReflectionProbeComposition, RoughnessToMipIsContinuousAndMonotonic)
	{
		AmbientLightingHarness harness{};
		const HarnessInit init{ harness.Init() };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.AmbientLightingTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		// mip ごとに値の違うプリフィルタ済みキューブ(mip 0 = 1.0 … mip 4 = 0.2)。粗さ → mip = 粗さ × (mip 数 − 1) を
		// 3 線形で引くので、粗さを 0 → 1 に動かすと値は段なく単調に下がる。mip を整数に丸める・点サンプルにすると mip の境で
		// 0.2 の段が出る(粗さが連続に変わる面 = 濡れ具合のグラデーション等に縞が出る)。
		ProbeSpec probe{};
		probe.halfExtents[0] = 4.0f; probe.halfExtents[1] = 4.0f; probe.halfExtents[2] = 4.0f;
		probe.specularMips = { 1.0f, 0.8f, 0.6f, 0.4f, 0.2f };
		constexpr uint32_t kSteps{ 201 };
		std::vector<AmbientSample> samples{};
		for (uint32_t i = 0; i < kSteps; ++i)
		{
			const float roughness{ static_cast<float>(i) / static_cast<float>(kSteps - 1) };
			samples.push_back(MakeAmbientSample(0.0f, 0.0f, 0.0f, 0, 1, 0, roughness));
		}
		const std::vector<AmbientResult> r{ harness.EvaluateProbes({ probe }, samples, 0.1f, 0.2f) };
		ASSERT_EQ(CountNonFinite(reinterpret_cast<const float*>(r.data()), r.size() * 8), 0u) << "NaN / Inf";
		std::vector<float> profile{};
		for (const AmbientResult& v : r) { profile.push_back(v.second[0]); }
		const ScanlineSmoothness s{ MeasureScanline(profile, -1, 1.0e-4f) };
		const float linearStep{ 0.8f / static_cast<float>(kSteps - 1) };
		std::printf("[probe mip] 最大の段 %.5f / 線形の 1 歩 %.5f / 最大の折れ %.6f / 逆転 %u\n", s.maxStep, linearStep, s.maxKink, s.reversals);
		EXPECT_NEAR(profile.front(), 1.0f, 2.0e-3f) << "粗さ 0 = mip 0";
		EXPECT_NEAR(profile.back(), 0.2f, 2.0e-3f) << "粗さ 1 = 最後の mip";
		EXPECT_EQ(s.reversals, 0u) << "粗さを上げて値が戻る(mip の選び方が単調でない)";
		EXPECT_LT(s.maxStep, 2.0f * linearStep) << "mip の境で段が出る(mip の丸め・点サンプル?)";
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}
}
