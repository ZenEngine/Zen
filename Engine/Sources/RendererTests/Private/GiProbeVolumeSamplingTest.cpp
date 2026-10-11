#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include "TestAmbientLightingHarness.h"
#include "TestImageAnalysis.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

// GI プローブボリュームの読み方(SceneLighting.EvaluateAmbientDiffuseBase → DeferredCommon.SampleProbeVolumeAdaptive)の
// 関数単体テスト。インデックス格子・ブリックメタ・プール(416B/プローブ)を手で作り(ベイクも DXR も使わない)、標本を評価する。
//   1. 敵対的な掃引(格子の端・セル/ブリックの境界ちょうど・掠める法線・全プローブ無効・空 SH 無し)で NaN / Inf / 負値が出ない
//   2. ブリックの境界をまたいでも値が飛ばず、プローブ間隔ごとの段々(テラス)にならない
//   3. ボリュームの外側の境界(空 SH へのフェード)に段・逆転・傾きの折れ(マッハバンド)が無い
//   4. 全プローブが無効(壁の中)なら空 SH へ戻る(重み 0)
//   5. フォグの環境光(EvaluateAmbientIsotropicRadiance): 立体角平均の放射輝度 = L0 だけ。法線に依らず、範囲外・無効・未準備は空へ戻る
namespace zen::test
{
	namespace
	{
		/** 2×2×2 セル(各 3m、プローブ間隔 1m)= [0, 6]³ のボリューム。 */
		[[nodiscard]] GiVolumeSpec MakeVolume()
		{
			GiVolumeSpec spec{};
			spec.cellSize = 3.0f;
			spec.cellCounts[0] = 2; spec.cellCounts[1] = 2; spec.cellCounts[2] = 2;
			return spec;
		}

		[[nodiscard]] HarnessInit InitOrReport(AmbientLightingHarness& harness)
		{
			return harness.Init();
		}
	}

	TEST(GiProbeVolumeSampling, AdversarialSweepIsFiniteAndNonNegative)
	{
		AmbientLightingHarness harness{};
		const HarnessInit init{ InitOrReport(harness) };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.AmbientLightingTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		// 位置: 格子の外・端・フェードの内端・セル/ブリックの境界ちょうど・その前後・内部。
		const float coords[]{ -0.5f, 0.0f, 0.25f, 1.5f, 2.999f, 3.0f, 3.001f, 4.5f, 6.0f, 6.5f };
		// 法線(兼 視線): 軸 6 と対角、掠める向き(成分 1e-7)。
		const float dirs[][3]{ { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }, { 1, 1, 1 }, { 1, 1.0e-7f, 0 } };
		std::vector<AmbientSample> samples{};
		for (const float x : coords)
		{
			for (const float y : coords)
			{
				for (const float z : coords)
				{
					for (const auto& d : dirs)
					{
						samples.push_back(MakeAmbientSample(x, y, z, d[0], d[1], d[2]));
						AmbientSample opposite{ MakeAmbientSample(x, y, z, d[0], d[1], d[2]) };
						opposite.direction[0] = -opposite.direction[0]; // 視線が法線と逆(裏から見る)
						opposite.direction[1] = -opposite.direction[1];
						opposite.direction[2] = -opposite.direction[2];
						samples.push_back(opposite);
					}
				}
			}
		}
		const auto linear = [](const float x, const float, const float) { return 0.1f + 0.1f * x; };
		struct Variant final { const char* name; float validity; float sky; float normalBias; };
		const Variant variants[]{
			{ "通常", 1.0f, 0.2f, 0.0f },
			{ "法線バイアスあり", 1.0f, 0.2f, 0.3f },
			{ "全プローブ無効", 0.0f, 0.2f, 0.0f },
			{ "空 SH 無し", 1.0f, -1.0f, 0.0f },
			{ "全プローブ無効・空 SH 無し", 0.0f, -1.0f, 0.0f },
		};
		for (const Variant& v : variants)
		{
			GiVolumeSpec spec{ MakeVolume() };
			spec.validity = v.validity;
			spec.normalBias = v.normalBias;
			const std::vector<AmbientResult> r{ harness.EvaluateGiVolume(spec, linear, v.sky, samples) };
			const float* values{ reinterpret_cast<const float*>(r.data()) };
			const uint32_t nonFinite{ CountNonFinite(values, r.size() * 8) };
			const uint32_t negative{ CountNegative(values, r.size() * 8) };
			uint32_t outOfRange{ 0 };
			for (const AmbientResult& x : r)
			{
				outOfRange += (x.first[3] < 0.0f || x.first[3] > 1.0f || x.second[0] < 0.0f || x.second[0] > 1.0f) ? 1u : 0u;
			}
			std::printf("[gi sweep] %s: 標本 %zu / NaN・Inf %u / 負値 %u / 空可視率・重みの範囲外 %u\n",
				v.name, samples.size(), nonFinite, negative, outOfRange);
			EXPECT_EQ(nonFinite, 0u) << v.name << ": GI ボリュームの読み方が NaN / Inf を出した";
			EXPECT_EQ(negative, 0u) << v.name << ": 負の放射照度";
			EXPECT_EQ(outOfRange, 0u) << v.name << ": 空可視率・GI の重みが [0, 1] の外";
		}
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	TEST(GiProbeVolumeSampling, BrickBoundariesAreContinuous)
	{
		AmbientLightingHarness harness{};
		const HarnessInit init{ InitOrReport(harness) };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.AmbientLightingTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		// x に比例して明るくなるプローブ(0.1 + 0.1x)。x = 3 はブリック(セル)の境界。y・z はセルの内部と境界ちょうどの 2 通り。
		const auto linear = [](const float x, const float, const float) { return 0.1f + 0.1f * x; };
		constexpr uint32_t kSteps{ 241 };
		constexpr float kStart{ 1.6f }; // 外側のフェード(端から半セル = 1.5m)に入らない範囲
		constexpr float kEnd{ 4.4f };
		const float planes[]{ 1.5f, 3.0f };
		for (const float yz : planes)
		{
			std::vector<AmbientSample> samples{};
			for (uint32_t i = 0; i < kSteps; ++i)
			{
				const float x{ kStart + (kEnd - kStart) * static_cast<float>(i) / static_cast<float>(kSteps - 1) };
				samples.push_back(MakeAmbientSample(x, yz, yz, 0, 1, 0));
			}
			const std::vector<AmbientResult> r{ harness.EvaluateGiVolume(MakeVolume(), linear, 0.2f, samples) };
			ASSERT_EQ(CountNonFinite(reinterpret_cast<const float*>(r.data()), r.size() * 8), 0u) << "NaN / Inf";
			std::vector<float> profile{};
			for (const AmbientResult& v : r) { profile.push_back(v.first[0]); }
			const ScanlineSmoothness s{ MeasureScanline(profile, +1, 1.0e-4f) };
			const float linearStep{ 0.1f * (kEnd - kStart) / static_cast<float>(kSteps - 1) };
			std::printf("[gi brick] y = z = %.1f: 最大の段 %.5f / 線形の 1 歩 %.5f / 逆転 %u / 両端 %.4f → %.4f\n",
				yz, s.maxStep, linearStep, s.reversals, profile.front(), profile.back());
			EXPECT_EQ(s.reversals, 0u) << "y = z = " << yz << ": x とともに単調に明るくならない";
			// 両端は場所の値(0.1 + 0.1x)を読む = 別々のブリックのプローブを読み分けている(1 つのプローブを読み続ける壊れ方は
			// 段も逆転も出さないので、値そのもので見る)。
			EXPECT_NEAR(profile.front(), 0.1f + 0.1f * kStart, 0.01f) << "y = z = " << yz << ": 左端の値";
			EXPECT_NEAR(profile.back(), 0.1f + 0.1f * kEnd, 0.01f) << "y = z = " << yz << ": 右端の値";
			// しきい値の根拠(2026-10-04 実測。最大の段 / 線形の 1 歩): 正しい実装 = 1.15(y = z = 1.5)/ 1.9(3.0)。
			// トライリニアの重みごとソフトクラッシュすると最寄りのプローブだけが効き、プローブ間隔ごとの段々(テラス)になって 3.5。
			EXPECT_LT(s.maxStep, 2.5f * linearStep) << "y = z = " << yz << ": 値が飛ぶ・段々になる(ブリック境界の不連続 / 重みの潰し方)";
		}
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	TEST(GiProbeVolumeSampling, VolumeEdgeFadeHasNoStepsReversalsOrKinks)
	{
		AmbientLightingHarness harness{};
		const HarnessInit init{ InitOrReport(harness) };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.AmbientLightingTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		// 一様なプローブ(1.0)のボリュームの外側の面(x = 0)を内 → 外へ横切る。外は空 SH(0.2)。境界の半セル(1.5m)で
		// GI → 空へフェードする。線形のフェードは両端で傾きが折れ、GI の効く範囲の縁に明暗の筋(マッハバンド)が出る。
		constexpr float kSky{ 0.2f };
		constexpr uint32_t kSteps{ 241 };
		constexpr float kStart{ 3.0f };
		constexpr float kEnd{ -1.0f };
		std::vector<AmbientSample> samples{};
		for (uint32_t i = 0; i < kSteps; ++i)
		{
			const float x{ kStart + (kEnd - kStart) * static_cast<float>(i) / static_cast<float>(kSteps - 1) };
			samples.push_back(MakeAmbientSample(x, 3.0f, 3.0f, 0, 1, 0));
		}
		const auto uniform = [](const float, const float, const float) { return 1.0f; };
		const std::vector<AmbientResult> r{ harness.EvaluateGiVolume(MakeVolume(), uniform, kSky, samples) };
		ASSERT_EQ(CountNonFinite(reinterpret_cast<const float*>(r.data()), r.size() * 8), 0u) << "NaN / Inf";
		std::vector<float> profile{};
		for (const AmbientResult& v : r) { profile.push_back(v.first[0]); }
		const ScanlineSmoothness s{ MeasureScanline(profile, -1, 1.0e-4f) };
		const float linearStep{ (1.0f - kSky) * (kStart - kEnd) / 1.5f / static_cast<float>(kSteps - 1) };
		std::printf("[gi edge] 最大の段 %.5f / 線形の 1 歩 %.5f / 最大の折れ %.6f(折れ/段 = %.3f)/ 逆転 %u\n",
			s.maxStep, linearStep, s.maxKink, s.maxKink / (std::max)(s.maxStep, 1.0e-9f), s.reversals);
		ASSERT_EQ(s.nonFinite, 0u);
		EXPECT_NEAR(profile.front(), 1.0f, 2.0e-3f) << "内側 = GI";
		EXPECT_NEAR(profile.back(), kSky, 2.0e-3f) << "外側 = 空 SH";
		EXPECT_EQ(s.reversals, 0u) << "フェードが単調でない";
		EXPECT_LT(s.maxStep, 2.0f * linearStep) << "フェードに段がある(C0 の不連続)";
		EXPECT_LT(s.maxKink, 0.25f * s.maxStep) << "フェードの端で傾きが折れる(マッハバンドの原因)";
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	TEST(GiProbeVolumeSampling, AllInvalidProbesFallBackToSky)
	{
		AmbientLightingHarness harness{};
		const HarnessInit init{ InitOrReport(harness) };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.AmbientLightingTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		GiVolumeSpec spec{ MakeVolume() };
		spec.validity = 0.0f; // 全プローブが壁の中
		const auto uniform = [](const float, const float, const float) { return 1.0f; };
		const std::vector<AmbientSample> samples{ MakeAmbientSample(3.0f, 3.0f, 3.0f, 0, 1, 0), MakeAmbientSample(1.2f, 4.4f, 2.0f, 1, 0, 0) };
		const std::vector<AmbientResult> r{ harness.EvaluateGiVolume(spec, uniform, 0.2f, samples) };
		for (const AmbientResult& v : r)
		{
			EXPECT_NEAR(v.first[0], 0.2f, 2.0e-3f) << "有効なプローブが無ければ空 SH";
			EXPECT_EQ(v.second[0], 0.0f) << "GI の重み 0";
			EXPECT_NEAR(v.first[3], 1.0f, 1.0e-6f) << "空可視率は GI 無し = 1";
		}
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	// 準備度(動的更新のプローブの状態。幾何の validity とは別の量。Docs/Design/DynamicGlobalIlluminationPlan.md D5):
	//   0 = まだ更新していない(ゼロ埋め)→ validity が 1 でも寄与させない(空 SH)。
	//   途中 = GI の重みが準備度に比例 = 空 SH から GI へ連続に移る(跳ばない)。1 = 従来どおり。
	TEST(GiProbeVolumeSampling, ReadinessFadesBetweenSkyAndVolume)
	{
		AmbientLightingHarness harness{};
		const HarnessInit init{ InitOrReport(harness) };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.AmbientLightingTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		const auto uniform = [](const float, const float, const float) { return 1.0f; };
		const std::vector<AmbientSample> samples{ MakeAmbientSample(3.0f, 3.0f, 3.0f, 0, 1, 0), MakeAmbientSample(1.2f, 4.4f, 2.0f, 1, 0, 0) };
		const float kSky{ 0.2f };
		// 準備済み(準備度 1)の GI の重み = 境界フェードなど、準備度と無関係な分。サンプルごとに違う(2 つ目は格子の縁に近い)。
		const std::vector<AmbientResult> ready{ harness.EvaluateGiVolume(MakeVolume(), uniform, kSky, samples) };
		ASSERT_EQ(ready.size(), samples.size());
		for (const AmbientResult& v : ready)
		{
			ASSERT_GT(v.second[0], 0.5f) << "前提: 準備済みのボリュームの中では GI が効いている";
		}
		std::vector<float> previousWeight(samples.size(), -1.0f);
		for (const float readiness : { 0.0f, 0.125f, 0.5f, 0.875f, 1.0f })
		{
			GiVolumeSpec spec{ MakeVolume() };
			spec.readiness = readiness; // validity は 1 のまま(有効なプローブ。まだ値が溜まっていないだけ)
			const std::vector<AmbientResult> r{ harness.EvaluateGiVolume(spec, uniform, kSky, samples) };
			ASSERT_EQ(r.size(), samples.size());
			for (size_t i = 0; i < r.size(); ++i)
			{
				const float expectedWeight{ ready[i].second[0] * readiness };
				EXPECT_NEAR(r[i].second[0], expectedWeight, 2.0e-3f) << "GI の重みが準備度に比例していない(readiness = " << readiness << ")";
				EXPECT_NEAR(r[i].first[0], kSky + (1.0f - kSky) * expectedWeight, 4.0e-3f)
					<< "空 SH(0.2)と GI(1.0)の間を準備度で連続に補間していない(readiness = " << readiness << ")";
				EXPECT_GT(r[i].second[0], previousWeight[i]) << "準備度を上げても GI の重みが増えない";
				previousWeight[i] = r[i].second[0];
			}
		}
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	// フォグの環境光(面を持たない点。VolumetricFog の CsFogScatter が使う)。プローブは上向きに偏った光(SH 係数 1)と、
	// 上下の平均では打ち消されない L2 の成分(係数 6 = 3z²−1)を持つ: 面の拡散の基底は法線で値が変わる(前提の確認)が、
	// フォグの等方の入力は L0 = 立体角平均だけで、法線・視線に依らない(旧方式の「上下の放射照度の平均」なら 1 − 0.315 × 0.5)。
	TEST(GiProbeVolumeIsotropic, UsesSolidAngleAverageAndIgnoresNormal)
	{
		AmbientLightingHarness harness{};
		const HarnessInit init{ InitOrReport(harness) };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.AmbientLightingTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		GiVolumeSpec spec{ MakeVolume() };
		spec.shUp = 0.5f;
		spec.shZz = 0.5f;
		const auto uniform = [](const float, const float, const float) { return 1.0f; };
		const std::vector<AmbientSample> samples{ MakeAmbientSample(3.0f, 3.0f, 3.0f, 0, 1, 0), MakeAmbientSample(3.0f, 3.0f, 3.0f, 0, -1, 0),
			MakeAmbientSample(3.0f, 3.0f, 3.0f, 1, 0, 0) };
		const std::vector<AmbientResult> surface{ harness.EvaluateGiVolume(spec, uniform, 0.2f, samples) };
		ASSERT_EQ(surface.size(), samples.size());
		EXPECT_GT(surface[0].first[0] - surface[1].first[0], 0.4f) << "前提: 面の基底は上向きの法線で明るく、下向きで暗い";
		const std::vector<AmbientResult> fog{ harness.EvaluateGiVolume(spec, uniform, 0.2f, samples, AmbientLightingHarness::kGiIsotropicEntry) };
		ASSERT_EQ(fog.size(), samples.size());
		for (const AmbientResult& v : fog)
		{
			EXPECT_NEAR(v.first[0], 1.0f, 2.0e-3f) << "フォグの環境光 = プローブの立体角平均(L0 × Y0)。法線に依らない";
			EXPECT_NEAR(v.second[0], 1.0f, 1.0e-3f) << "ボリュームの中ほどでは GI の重み 1";
		}
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	// 範囲外・全プローブ無効・未準備では空(IsotropicRadianceSh)へ戻り、空も無ければ 0。準備度の途中は空と GI の間を連続に補間する。
	TEST(GiProbeVolumeIsotropic, FallsBackToSkyOutsideInvalidOrUnready)
	{
		AmbientLightingHarness harness{};
		const HarnessInit init{ InitOrReport(harness) };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.AmbientLightingTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		const auto uniform = [](const float, const float, const float) { return 1.0f; };
		const char* const fogEntry{ AmbientLightingHarness::kGiIsotropicEntry };
		const float kSky{ 0.2f };
		{
			// 空 SH にも上下の平均では消えない L2 の成分を入れる(空の等方の入力 = L0 だけ = 0.2)。
			GiVolumeSpec spec{ MakeVolume() };
			spec.skyShZz = 0.5f;
			const std::vector<AmbientSample> outside{ MakeAmbientSample(-4.0f, 3.0f, 3.0f, 0, 1, 0), MakeAmbientSample(3.0f, 9.0f, 3.0f, 0, 1, 0) };
			for (const AmbientResult& v : harness.EvaluateGiVolume(spec, uniform, kSky, outside, fogEntry))
			{
				EXPECT_NEAR(v.first[0], kSky, 2.0e-3f) << "ボリュームの外は空の立体角平均(L0 × Y0)";
				EXPECT_EQ(v.second[0], 0.0f);
			}
		}
		const std::vector<AmbientSample> center{ MakeAmbientSample(3.0f, 3.0f, 3.0f, 0, 1, 0) };
		{
			GiVolumeSpec spec{ MakeVolume() };
			spec.validity = 0.0f;
			const std::vector<AmbientResult> r{ harness.EvaluateGiVolume(spec, uniform, kSky, center, fogEntry) };
			ASSERT_EQ(r.size(), 1u);
			EXPECT_NEAR(r[0].first[0], kSky, 2.0e-3f) << "全プローブが壁の中なら空";
			EXPECT_EQ(r[0].second[0], 0.0f);
			const std::vector<AmbientResult> noSky{ harness.EvaluateGiVolume(spec, uniform, -1.0f, center, fogEntry) };
			ASSERT_EQ(noSky.size(), 1u);
			EXPECT_EQ(noSky[0].first[0], 0.0f) << "空も GI も無ければ 0";
		}
		for (const float readiness : { 0.0f, 0.5f, 1.0f })
		{
			GiVolumeSpec spec{ MakeVolume() };
			spec.readiness = readiness;
			const std::vector<AmbientResult> r{ harness.EvaluateGiVolume(spec, uniform, kSky, center, fogEntry) };
			ASSERT_EQ(r.size(), 1u);
			EXPECT_NEAR(r[0].second[0], readiness, 2.0e-3f) << "GI の重みが準備度に比例していない(readiness = " << readiness << ")";
			EXPECT_NEAR(r[0].first[0], kSky + (1.0f - kSky) * readiness, 4.0e-3f)
				<< "空(0.2)と GI(1.0)の間を準備度で連続に補間していない(readiness = " << readiness << ")";
		}
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	// 壁越しの漏れ: x > 3.5 のプローブ(明るい 1.0)は壁の向こう(深度モーメントが「すぐ近くに面」)、手前(暗い 0.1)は遮蔽なし。
	// 壁の手前の点(x = 3.4。トライリニアでは向こう側の重み 0.4 = 遮蔽を見なければ 0.46)では Chebyshev 可視性で向こう側が
	// ほぼ効かず、手前の値に近い。面を持たないフォグの経路は裏面の重みを使わないので、ここは Chebyshev だけが守っている。
	TEST(GiProbeVolumeIsotropic, ProbesBehindWallDoNotLeak)
	{
		AmbientLightingHarness harness{};
		const HarnessInit init{ InitOrReport(harness) };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.AmbientLightingTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		const auto brightBehindWall = [](const float x, const float, const float) { return x > 3.5f ? 1.0f : 0.1f; };
		const std::vector<AmbientSample> samples{ MakeAmbientSample(3.4f, 2.5f, 2.5f, 0, 1, 0) };
		{
			// 前提: 壁が無ければ、向こう側の明るさがトライリニアの重みどおりに混ざる。
			const std::vector<AmbientResult> open{ harness.EvaluateGiVolume(MakeVolume(), brightBehindWall, 0.0f, samples,
				AmbientLightingHarness::kGiIsotropicEntry) };
			ASSERT_EQ(open.size(), 1u);
			EXPECT_NEAR(open[0].first[0], 0.46f, 0.02f) << "前提: 壁なしなら 0.6 × 0.1 + 0.4 × 1.0";
		}
		GiVolumeSpec spec{ MakeVolume() };
		spec.wallX = 3.5f;
		const std::vector<AmbientResult> r{ harness.EvaluateGiVolume(spec, brightBehindWall, 0.0f, samples,
			AmbientLightingHarness::kGiIsotropicEntry) };
		ASSERT_EQ(r.size(), 1u);
		EXPECT_LT(r[0].first[0], 0.13f) << "壁の向こうの明るいプローブが漏れている(手前の値 0.1 に近いはず)";
		EXPECT_GT(r[0].first[0], 0.09f) << "手前のプローブまで消えている";
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}
}
