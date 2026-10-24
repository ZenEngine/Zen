#include <ZnRenderer/OceanSpectrum.h>
#include <ZnRenderer/OceanCut.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/FrameGate.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <random>
#include <set>
#include <vector>

// FFT 海洋の CPU 純関数(Docs/Design/Ocean.md §5): スペクトル(JONSWAP)と四分木 cut。
namespace zen::test
{
	// ---- スペクトル ----
	TEST(OceanSpectrum, DcIsZeroAndValuesAreFinite)
	{
		OceanSpectrumSettings s{};
		s.resolution = 128;
		EXPECT_EQ(OceanJonswapVariance(0.0f, 0.0f, s), 0.0f);
		double total{ 0.0 };
		for (uint32_t m = 0; m < s.resolution; ++m)
		{
			for (uint32_t n = 0; n < s.resolution; ++n)
			{
				float kx{ 0.0f };
				float kz{ 0.0f };
				OceanWaveVector(n, m, s, kx, kz);
				const float ph{ OceanJonswapVariance(kx, kz, s) };
				ASSERT_TRUE(std::isfinite(ph)) << n << "," << m;
				ASSERT_GE(ph, 0.0f);
				total += ph;
			}
		}
		EXPECT_GT(total, 0.0); // 風 8m/s で有意な波が立つ
	}

	TEST(OceanSpectrum, DirectionalDistributionFavoursWind)
	{
		// 周波数依存の方向分布(Hasselmann 型): 風下 > 直交 > 逆風 ≥ 0。cos² と違い直交/逆風も 0 ではない
		// (風波の乱れ)が、風下が支配的。
		OceanSpectrumSettings s{};
		const float k{ 2.0f * kOceanPi / 20.0f }; // 波長 20m
		const float along{ OceanJonswapVariance(k, 0.0f, s) };
		const float against{ OceanJonswapVariance(-k, 0.0f, s) };
		const float across{ OceanJonswapVariance(0.0f, k, s) };
		EXPECT_GT(along, 0.0f);
		EXPECT_GT(along, across * 4.0f);
		EXPECT_GT(across, against);
		EXPECT_GE(against, 0.0f);
	}

	TEST(OceanSpectrum, DirectionalSpreadIsNormalisedAndSwellSharpensLongWaves)
	{
		// ∫D dθ = 1(Q(s) の lnΓ 近似が正しい)を s の範囲で数値積分で確認。
		for (const float ratio : { 0.5f, 1.0f, 2.0f, 6.0f })
		{
			for (const float swell : { 0.0f, 0.5f, 1.0f })
			{
				const float omegaPeak{ 1.0f };
				double integral{ 0.0 };
				constexpr int n{ 4096 };
				for (int i = 0; i < n; ++i)
				{
					const double theta{ (static_cast<double>(i) + 0.5) / n * 2.0 * kOceanPi - kOceanPi };
					integral += OceanDirectionalSpread(static_cast<float>(std::cos(theta)), ratio * omegaPeak, omegaPeak, 8.0f, swell);
				}
				integral *= 2.0 * kOceanPi / n;
				EXPECT_NEAR(integral, 1.0, 2e-3) << "ratio=" << ratio << " swell=" << swell;
			}
		}
		// うねり: 長波(ω < ωp)ほど風下への集中が強まり、短波(ω ≫ ωp)への効きは弱い。
		// 集中度 = 風下 60° の相対値 D(60°)/D(0)(小さいほど揃っている)。
		const auto offAxis{ [](const float ratio, const float swell) {
			return OceanDirectionalSpread(0.5f, ratio, 1.0f, 8.0f, swell) / OceanDirectionalSpread(1.0f, ratio, 1.0f, 8.0f, swell);
		} };
		EXPECT_LT(offAxis(0.6f, 1.0f), offAxis(0.6f, 0.0f) * 0.1f);  // 長波: うねりで 10 分の 1 以下に絞られる
		EXPECT_GT(offAxis(8.0f, 1.0f), offAxis(8.0f, 0.0f) * 0.3f);  // 短波: 残る(風波の乱れ)
		// 高周波は方向が広がる(s 小)= ピーク付近より 60° の相対値が大きい。
		EXPECT_GT(offAxis(8.0f, 0.0f), offAxis(1.0f, 0.0f));
	}

	TEST(OceanSpectrum, SwellComponentAddsLongWaveEnergy)
	{
		// うねり成分: λs = 200m 付近の分散が swell で増え、風波の短波帯(λ = 5m)には効かない。
		// Hs = 1.2m × swell → 総分散 ≈ Hs²/16(Δk² の格子和 ≈ 積分)。
		OceanSpectrumSettings s{};
		s.resolution = 256;
		s.patchLength = 1211.0f; // うねりカスケードのパッチ
		s.swell = 0.0f;
		OceanSpectrumSettings withSwell{ s };
		withSwell.swell = 1.0f;
		const float kLong{ 2.0f * kOceanPi / 200.0f };
		const float kShort{ 2.0f * kOceanPi / 5.0f };
		EXPECT_GT(OceanSwellVariance(kLong, 0.0f, withSwell), 0.0f);
		EXPECT_EQ(OceanSwellVariance(kLong, 0.0f, s), 0.0f);
		EXPECT_LT(OceanSwellVariance(kShort, 0.0f, withSwell), OceanSwellVariance(kLong, 0.0f, withSwell) * 1e-3f);
		double variance{ 0.0 };
		for (uint32_t m = 0; m < s.resolution; ++m)
		{
			for (uint32_t n = 0; n < s.resolution; ++n)
			{
				float kx{ 0.0f };
				float kz{ 0.0f };
				OceanWaveVector(n, m, withSwell, kx, kz);
				variance += OceanSwellVariance(kx, kz, withSwell);
			}
		}
		const double hs{ 1.2 };
		EXPECT_NEAR(variance, hs * hs / 16.0, hs * hs / 16.0 * 0.15); // 格子離散化の誤差 15% 以内
		// うねり方向へ集中(直交はほぼ 0)。
		EXPECT_GT(OceanSwellVariance(kLong, 0.0f, withSwell), OceanSwellVariance(0.0f, kLong, withSwell) * 100.0f);
	}

	TEST(OceanSpectrum, SinglePassStatisticsMatchSeparateEstimators)
	{
		// 1 パス版(UpdateBounds が使う)は個別関数 2 本と同じ値(相対 1e-4。加算順の丸めのみ)。
		OceanSpectrumSettings s{};
		s.resolution = 128;
		s.windDirX = 0.6f;
		s.windDirZ = 0.8f;
		const OceanSpectrumStatistics stats{ EstimateOceanSpectrumStatistics(s) };
		const OceanAmplitudeBounds bounds{ EstimateOceanAmplitudeBounds(s) };
		const OceanSlopeResidualTable slope{ EstimateOceanSlopeResidual(s) };
		EXPECT_NEAR(stats.bounds.height, bounds.height, bounds.height * 1e-4f);
		EXPECT_NEAR(stats.bounds.horizontal, bounds.horizontal, bounds.horizontal * 1e-4f);
		EXPECT_NEAR(stats.slope.total, slope.total, slope.total * 1e-4f);
		for (uint32_t m = 0; m < kOceanSlopeTableMips; ++m)
		{
			EXPECT_NEAR(stats.slope.residualAlong[m], slope.residualAlong[m], slope.total * 1e-4f) << "mip " << m;
			EXPECT_NEAR(stats.slope.residualAcross[m], slope.residualAcross[m], slope.total * 1e-4f) << "mip " << m;
		}
	}

	TEST(OceanSpectrum, SynthesizedHeightVarianceMatchesSpectrumMoment)
	{
		// 波高の正規化(Ocean.md §1): GPU の H0(h0 = ξ·√Ph·kOceanInitialAmplitudeScale、ξ は実部/虚部独立の標準正規)と
		// 時間合成 h̃ = h0(k)e^{-iφ} + conj(h0(-k))e^{+iφ}(OceanSpectrum.slang)を CPU で再現し、Parseval(逆 FFT は無正規化
		// = 空間平均 |h|² = Σ|h̃|²)で実信号の分散を求める。期待値はスペクトルの 0 次モーメント m0 = ΣPh(Hs = 4√m0)。
		// 旧係数 1/√2 では 2·m0(Hs が √2 倍)になっていた。
		OceanSpectrumSettings s{};
		s.resolution = 64;
		const uint32_t n{ s.resolution };
		std::vector<double> ph(static_cast<size_t>(n) * n);
		double m0{ 0.0 };
		for (uint32_t m = 0; m < n; ++m)
		{
			for (uint32_t i = 0; i < n; ++i)
			{
				float kx{ 0.0f };
				float kz{ 0.0f };
				OceanWaveVector(i, m, s, kx, kz);
				ph[static_cast<size_t>(m) * n + i] = OceanTotalVariance(kx, kz, s);
				m0 += ph[static_cast<size_t>(m) * n + i];
			}
		}
		ASSERT_GT(m0, 0.0);

		std::mt19937 rng{ 1234u };
		std::normal_distribution<double> gauss{};
		const double c{ kOceanInitialAmplitudeScale };
		const std::complex<double> e{ std::cos(0.7), std::sin(0.7) }; // 位相は分散に効かない
		std::vector<std::complex<double>> xi(static_cast<size_t>(n) * n);
		const int trials{ 400 };
		double sum{ 0.0 };
		for (int trial = 0; trial < trials; ++trial)
		{
			for (std::complex<double>& value : xi)
			{
				const double re{ gauss(rng) };
				value = { re, gauss(rng) };
			}
			for (uint32_t m = 0; m < n; ++m)
			{
				for (uint32_t i = 0; i < n; ++i)
				{
					const size_t index{ static_cast<size_t>(m) * n + i };
					const size_t neg{ static_cast<size_t>((n - m) % n) * n + (n - i) % n }; // GPU の texelNeg(Nyquist 行は自己対)
					const std::complex<double> h0{ xi[index] * (std::sqrt(ph[index]) * c) };
					const std::complex<double> h0Neg{ xi[neg] * (std::sqrt(ph[neg]) * c) };
					sum += std::norm(h0 * std::conj(e) + std::conj(h0Neg) * e);
				}
			}
		}
		const double variance{ sum / trials };
		EXPECT_NEAR(variance, m0, m0 * 0.1) << "Hs = " << 4.0 * std::sqrt(variance) << "m(期待 " << 4.0 * std::sqrt(m0) << "m)";
	}

	TEST(OceanSpectrum, AmplitudeBoundsScaleWithWind)
	{
		OceanSpectrumSettings calm{};
		calm.windSpeed = 4.0f;
		OceanSpectrumSettings storm{};
		storm.windSpeed = 16.0f;
		const OceanAmplitudeBounds a{ EstimateOceanAmplitudeBounds(calm) };
		const OceanAmplitudeBounds b{ EstimateOceanAmplitudeBounds(storm) };
		EXPECT_GT(a.height, 0.0f);
		EXPECT_GT(b.height, a.height);
		EXPECT_GT(b.horizontal, a.horizontal);
		EXPECT_LT(b.height, 100.0f); // 16m/s でも現実的な上限
	}

	TEST(OceanSpectrum, BandWindowPartitionConservesEnergy)
	{
		// カスケードの帯域窓はハード分割 = 同一 k 格子上で窓 3 枚の分散合計が無窓と厳密に一致する
		// (エネルギーの二重計上・取りこぼしがない)。境界は [kMin, kMax) の半開区間。
		OceanSpectrumSettings full{};
		full.resolution = 128;
		const float kb1{ 2.0f * kOceanPi / 21.3f };
		const float kb2{ 2.0f * kOceanPi / 4.27f };
		OceanSpectrumSettings low{ full };
		low.kMax = kb1;
		OceanSpectrumSettings mid{ full };
		mid.kMin = kb1;
		mid.kMax = kb2;
		OceanSpectrumSettings high{ full };
		high.kMin = kb2;
		double sumFull{ 0.0 };
		double sumParts{ 0.0 };
		for (uint32_t m = 0; m < full.resolution; ++m)
		{
			for (uint32_t n = 0; n < full.resolution; ++n)
			{
				float kx{ 0.0f };
				float kz{ 0.0f };
				OceanWaveVector(n, m, full, kx, kz);
				sumFull += OceanJonswapVariance(kx, kz, full);
				sumParts += OceanJonswapVariance(kx, kz, low) + OceanJonswapVariance(kx, kz, mid)
					+ OceanJonswapVariance(kx, kz, high);
			}
		}
		EXPECT_GT(sumFull, 0.0);
		// 帯域窓はハード分割なので数学的には同値。許容は float 加算順/FMA の丸め(Profile の最適化で
		// 相対 2e-9 程度ずれる)を吸収する 1e-7(二重計上があれば 1e-2 級でずれるので検出力は十分)。
		EXPECT_NEAR(sumParts, sumFull, sumFull * 1e-7);
	}

	TEST(OceanSpectrum, HashIsDeterministic)
	{
		EXPECT_EQ(OceanHashUint(12345u), OceanHashUint(12345u));
		EXPECT_NE(OceanHashUint(1u), OceanHashUint(2u));
	}

	// ---- 四分木 cut ----
	namespace
	{
		[[nodiscard]] bool IsSorted(const std::vector<OceanNodeKey>& cut)
		{
			for (size_t i = 1; i < cut.size(); ++i)
			{
				if (cut[i - 1].Packed() >= cut[i].Packed())
				{
					return false;
				}
			}
			return true;
		}

		/** 隣接する cut ノードの LOD 差が ≤1 か(4 方向の同 LOD 格子の隣を覆うノードで判定)。 */
		[[nodiscard]] uint32_t MaxNeighbourLodDelta(const OceanCutParams& params, const std::vector<OceanNodeKey>& cut)
		{
			std::set<uint64_t> set{};
			for (const OceanNodeKey& k : cut) set.insert(k.Packed());
			uint32_t worst{ 0 };
			for (const OceanNodeKey& k : cut)
			{
				const int32_t d[4][2]{ { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
				for (const auto& n : d)
				{
					for (uint32_t l = k.lod; l < params.lodCount; ++l)
					{
						const int32_t gx{ static_cast<int32_t>(std::floor(static_cast<double>(k.gridX + n[0]) / (1 << (l - k.lod)))) };
						const int32_t gz{ static_cast<int32_t>(std::floor(static_cast<double>(k.gridZ + n[1]) / (1 << (l - k.lod)))) };
						if (set.count(OceanNodeKey{ l, gx, gz }.Packed()) != 0)
						{
							worst = (std::max)(worst, l - k.lod);
							break;
						}
					}
				}
			}
			return worst;
		}
	}

	TEST(OceanCut, RootsOnlyWhenCameraFar)
	{
		OceanCutParams params{};
		std::vector<OceanNodeKey> cut{};
		ComputeOceanCut(params, Vector3f{ 0.0f, 50000.0f, 0.0f }, cut);
		EXPECT_EQ(cut.size(), 9u); // root 3×3 のみ
		EXPECT_TRUE(IsSorted(cut));
		for (const OceanNodeKey& k : cut)
		{
			EXPECT_EQ(k.lod, params.lodCount - 1);
		}
	}

	TEST(OceanCut, SplitsNearCameraWithinBudgetAndLodDeltaOne)
	{
		OceanCutParams params{};
		std::vector<OceanNodeKey> cut{};
		ComputeOceanCut(params, Vector3f{ 100.0f, 5.0f, -300.0f }, cut);
		EXPECT_TRUE(IsSorted(cut));
		EXPECT_LE(cut.size(), params.maxNodes);
		EXPECT_GT(cut.size(), 9u);
		bool hasLod0{ false };
		for (const OceanNodeKey& k : cut) hasLod0 |= (k.lod == 0);
		EXPECT_TRUE(hasLod0);
		EXPECT_LE(MaxNeighbourLodDelta(params, cut), 1u);
	}

	TEST(OceanCut, KeysAreWorldAbsoluteAcrossRecenter)
	{
		OceanCutParams params{};
		std::vector<OceanNodeKey> a{};
		std::vector<OceanNodeKey> b{};
		ComputeOceanCut(params, Vector3f{ 10.0f, 5.0f, 10.0f }, a);
		ComputeOceanCut(params, Vector3f{ 10.0f + params.lod0SizeMeters * 0.5f, 5.0f, 10.0f }, b);
		// 半ノード移動では LOD0 の多くが共有される(キーが世界絶対 = 再配置で変わらない)。
		std::set<uint64_t> setA{};
		for (const OceanNodeKey& k : a) setA.insert(k.Packed());
		uint32_t shared{ 0 };
		for (const OceanNodeKey& k : b) shared += setA.count(k.Packed()) != 0 ? 1u : 0u;
		EXPECT_GT(shared, 0u);
	}

	TEST(OceanCut, CoverageIsCompleteUnderBudgetPressure)
	{
		// 予算が逼迫しても被覆に穴が開かない(ノードは分割か残留のどちらか):
		// cut の面積合計 = root 3×3 の面積、かつキーは一意。8 段・地表カメラ = 分割要求が予算を大きく超える。
		OceanCutParams params{};
		params.lodCount = 8;
		params.maxNodes = 128;
		for (const float y : { 2.0f, 50.0f, 1000.0f })
		{
			std::vector<OceanNodeKey> cut{};
			ComputeOceanCut(params, Vector3f{ 123.0f, y, -456.0f }, cut);
			ASSERT_LE(cut.size(), size_t{ 128 });
			std::set<uint64_t> unique{};
			double area{ 0.0 };
			for (const OceanNodeKey& k : cut)
			{
				ASSERT_TRUE(unique.insert(k.Packed()).second);
				const double size{ static_cast<double>(OceanNodeSize(params, k.lod)) };
				area += size * size;
			}
			const double rootSize{ static_cast<double>(OceanNodeSize(params, params.lodCount - 1)) };
			EXPECT_NEAR(area, 9.0 * rootSize * rootSize, 1.0) << "y=" << y;
			EXPECT_LE(MaxNeighbourLodDelta(params, cut), 1u) << "y=" << y;
		}
	}

	TEST(OceanCut, NeighbourLodDeltaIsAlwaysAtMostOne)
	{
		// **不変条件**: restricted quadtree は予算がどこで尽きても隣接 LOD 差 ≤1(ランダム走査で恒久検証)。
		// 旧実装(距離分割 → 事後修復)は実運用パラメータの地表カメラ 97% で差 2〜3 が残り、
		// ComputeOceanEdgeLodDelta(lod+1 のみ検索)が吸着できない亀裂になっていた(2026-09-01 実測)。
		OceanCutParams params{};
		params.lodCount = 8;
		params.maxNodes = 128;
		std::mt19937 rng{ 12345 };
		std::uniform_real_distribution<float> uxz{ -32768.0f, 32768.0f };
		std::vector<OceanNodeKey> cut{};
		const auto check{ [&](const Vector3f& camera) {
			ComputeOceanCut(params, camera, cut);
			ASSERT_LE(cut.size(), size_t{ params.maxNodes });
			EXPECT_LE(MaxNeighbourLodDelta(params, cut), 1u)
				<< "cam=(" << camera.GetX() << "," << camera.GetY() << "," << camera.GetZ() << ")";
			double area{ 0.0 };
			bool hasLod0{ false };
			for (const OceanNodeKey& k : cut)
			{
				const double size{ static_cast<double>(OceanNodeSize(params, k.lod)) };
				area += size * size;
				hasLod0 |= k.lod == 0;
			}
			const double rootSize{ static_cast<double>(OceanNodeSize(params, params.lodCount - 1)) };
			EXPECT_NEAR(area, 9.0 * rootSize * rootSize, 1.0);
			if (camera.GetY() < 10.0f)
			{
				EXPECT_TRUE(hasLod0) << "地表カメラは LOD0 に届くこと(予算 128 の根拠)";
			}
		} };
		check(Vector3f{ 1460.5f, 1.2f, -9386.0f }); // 旧実装で差 2 が実証された座標(外部レビュー)
		for (const float y : { 1.2f, 50.0f, 300.0f })
		{
			for (int i = 0; i < 200; ++i)
			{
				check(Vector3f{ uxz(rng), y, uxz(rng) });
			}
		}
	}

	TEST(OceanSpectrum, SlopeResidualTableIsMonotoneAndBounded)
	{
		// 未解像傾き分散表(有効 roughness 用): mip 0 は 0、mip が粗くなるほど単調増加、上限は総分散。
		// 最終段(2×2)では総分散のほぼ全部が失われる(box 平均で傾きが消える)。
		OceanSpectrumSettings s{};
		s.resolution = 128;
		s.patchLength = 256.0f;
		s.windSpeed = 8.0f;
		s.fetch = 100000.0f;
		const OceanSlopeResidualTable table{ EstimateOceanSlopeResidual(s) };
		EXPECT_GT(table.total, 0.0f);
		EXPECT_EQ(table.residualAlong[0], 0.0f);
		EXPECT_EQ(table.residualAcross[0], 0.0f);
		for (uint32_t m = 1; m < kOceanSlopeTableMips; ++m)
		{
			const float r{ table.residualAlong[m] + table.residualAcross[m] };
			const float prev{ table.residualAlong[m - 1] + table.residualAcross[m - 1] };
			EXPECT_GE(r, prev - 1e-9f) << "mip " << m;
			EXPECT_LE(r, table.total * (1.0f + 1e-5f)) << "mip " << m;
		}
		EXPECT_GT(table.residualAlong[6] + table.residualAcross[6], table.total * 0.9f); // 128/64 = 2 テクセル = ほぼ平坦
		// 異方性: 風向の枝(along)の傾き分散が直交より大きい(方向分布が風下に集中 = 風下向きの波数が支配)。
		EXPECT_GT(table.residualAlong[6], table.residualAcross[6] * 1.5f);
		// 帯域窓の外(kMin > Nyquist)は分散 0。
		OceanSpectrumSettings empty{ s };
		empty.kMin = 1.0e6f;
		const OceanSlopeResidualTable none{ EstimateOceanSlopeResidual(empty) };
		EXPECT_EQ(none.total, 0.0f);
	}

	TEST(FrameGate, FirstContextDrivesAndSurvivesContextLoss)
	{
		// context ごとに異なる FrameCount(毎フレーム +1)が混ざっても、フレームに 1 回だけ true。
		FrameGate gate{};
		EXPECT_TRUE(gate.Begin(100));  // frame n: A=100 が駆動
		EXPECT_FALSE(gate.Begin(100)); // 同 view の再呼び出し
		EXPECT_FALSE(gate.Begin(3));   // 同フレームの若い context B
		EXPECT_TRUE(gate.Begin(101));  // frame n+1: A が進んだ
		EXPECT_FALSE(gate.Begin(4));   // B(同フレーム)
		// A が閉じた: B だけが進む → 次フレームで B が駆動する(旧実装は 100 フレーム凍結)。
		EXPECT_TRUE(gate.Begin(5));
		EXPECT_FALSE(gate.Begin(5));
		EXPECT_TRUE(gate.Begin(6));
		// 新規 context C(初出)は同フレーム扱いで skip、翌フレームは B が駆動。
		EXPECT_FALSE(gate.Begin(1000));
		EXPECT_TRUE(gate.Begin(7));
	}

	TEST(OceanCut, EdgeLodDeltaHandlesBothParitiesAndAllSides)
	{
		// 奇数/偶数格子どちらの側でも、粗い隣(lod+1)が -X/+X/-Z/+Z の各ビットに出ること。
		OceanCutParams params{};
		params.lodCount = 3;
		params.maxNodes = 64;
		// lod1 の (1,1) を lod0 の 4 つ (2..3, 2..3) に割り、その周囲 4 方向を lod1 で囲む。
		std::vector<OceanNodeKey> cut{ { 0, 2, 2 }, { 0, 3, 2 }, { 0, 2, 3 }, { 0, 3, 3 },
			{ 1, 0, 1 }, { 1, 2, 1 }, { 1, 1, 0 }, { 1, 1, 2 } };
		std::sort(cut.begin(), cut.end(), [](const OceanNodeKey& x, const OceanNodeKey& y) { return x.Packed() < y.Packed(); });
		EXPECT_EQ(ComputeOceanEdgeLodDelta(params, cut, OceanNodeKey{ 0, 2, 2 }), 0x101u);   // -X, -Z
		EXPECT_EQ(ComputeOceanEdgeLodDelta(params, cut, OceanNodeKey{ 0, 3, 2 }), 0x110u);   // +X, -Z
		EXPECT_EQ(ComputeOceanEdgeLodDelta(params, cut, OceanNodeKey{ 0, 2, 3 }), 0x1001u);  // -X, +Z
		EXPECT_EQ(ComputeOceanEdgeLodDelta(params, cut, OceanNodeKey{ 0, 3, 3 }), 0x1010u);  // +X, +Z
	}

	TEST(SkyAtmosphere, SunTransmittanceIsPhysical)
	{
		// 太陽の大気透過率(CPU 積分): 天頂で 1 に近く(青が最も減衰)、地平線近くで赤 > 青、地平線下で 0、
		// 高度が上がるほど透過率が上がる。
		SkyAtmosphereParams params{};
		const Vector3f zenith{ SkyAtmosphereFeature::ComputeSunTransmittance(params, Vector3f{ 0.0f, 1.0f, 0.0f }, 0.0f) };
		EXPECT_GT(zenith.GetX(), 0.85f);
		EXPECT_GT(zenith.GetX(), zenith.GetZ()); // Rayleigh: 青が先に減衰
		EXPECT_LT(zenith.GetZ(), 1.0f);
		const Vector3f low{ SkyAtmosphereFeature::ComputeSunTransmittance(params, Vector3f{ 1.0f, 0.03f, 0.0f }, 0.0f) };
		EXPECT_GT(low.GetX(), low.GetZ() * 2.0f); // 夕日: 赤が青の 2 倍以上残る
		EXPECT_LT(low.GetX(), zenith.GetX());
		const Vector3f below{ SkyAtmosphereFeature::ComputeSunTransmittance(params, Vector3f{ 1.0f, -0.05f, 0.0f }, 0.0f) };
		EXPECT_EQ(below.GetX(), 0.0f);
		const Vector3f high{ SkyAtmosphereFeature::ComputeSunTransmittance(params, Vector3f{ 1.0f, 0.2f, 0.0f }, 10.0f) };
		const Vector3f sea{ SkyAtmosphereFeature::ComputeSunTransmittance(params, Vector3f{ 1.0f, 0.2f, 0.0f }, 0.0f) };
		EXPECT_GT(high.GetZ(), sea.GetZ());
		// 方向は正規化されていなくてもよい(長さは無視)。
		const Vector3f scaled{ SkyAtmosphereFeature::ComputeSunTransmittance(params, Vector3f{ 0.0f, 5.0f, 0.0f }, 0.0f) };
		EXPECT_NEAR(scaled.GetY(), zenith.GetY(), 1e-6f);
	}

	TEST(OceanCut, EdgeLodDeltaMarksCoarserNeighbour)
	{
		OceanCutParams params{};
		params.lodCount = 2;
		params.maxNodes = 64;
		// 手組み: (1,0,0) の左下を (0,0,0)(0,1,0)(0,0,1)(0,1,1) に割った cut + 隣 (1,1,0)。
		std::vector<OceanNodeKey> cut{ { 0, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 1, 1 }, { 1, 1, 0 } };
		std::sort(cut.begin(), cut.end(), [](const OceanNodeKey& x, const OceanNodeKey& y) { return x.Packed() < y.Packed(); });
		const uint32_t delta{ ComputeOceanEdgeLodDelta(params, cut, OceanNodeKey{ 0, 1, 0 }) };
		EXPECT_EQ(delta & 0x10u, 0x10u); // +X 側は lod1 に覆われる
		EXPECT_EQ(delta & 0x1u, 0u);     // -X 側は同 LOD
		EXPECT_EQ(delta & 0x100u, 0u);   // -Z は未被覆(root 外)= 吸着なし
	}

	TEST(OceanCut, CornerLodDeltaSeesDiagonalCoarserNodes)
	{
		// 角の LOD 差 = 角を共有するノードのうち最も粗いものとの差(0..2)。辺だけを見ると、斜めにだけ接する粗いノードとの
		// 角 1 点を取りこぼす(restricted quadtree は 4 隣接しか制約しないので斜めは 2 段粗くなり得る)。
		OceanCutParams params{};
		params.lodCount = 4;
		params.maxNodes = 64;
		// lod2 (0,0) を lod1 に割り、その (1,1) を lod0 (2..3, 2..3) に割る。lod2 (1,0) と (0,1) は lod1 に割り、
		// lod2 (1,1) は残す = lod0 (3,3) の +X+Z 角は斜めの lod2 (1,1) と共有(2 段粗い)。
		std::vector<OceanNodeKey> cut{
			{ 0, 2, 2 }, { 0, 3, 2 }, { 0, 2, 3 }, { 0, 3, 3 },
			{ 1, 0, 0 }, { 1, 1, 0 }, { 1, 0, 1 },
			{ 1, 2, 0 }, { 1, 3, 0 }, { 1, 2, 1 }, { 1, 3, 1 },
			{ 1, 0, 2 }, { 1, 1, 2 }, { 1, 0, 3 }, { 1, 1, 3 },
			{ 2, 1, 1 } };
		std::sort(cut.begin(), cut.end(), [](const OceanNodeKey& x, const OceanNodeKey& y) { return x.Packed() < y.Packed(); });
		EXPECT_EQ(MaxNeighbourLodDelta(params, cut), 1u) << "手組み cut も辺の不変条件(ΔLOD ≤ 1)を満たす";
		EXPECT_EQ(ComputeOceanEdgeLodDelta(params, cut, OceanNodeKey{ 0, 3, 3 }), 0x1010u);   // +X, +Z が lod1
		// 角 nibble: (-X,-Z) @0 / (+X,-Z) @4 / (-X,+Z) @8 / (+X,+Z) @12。
		EXPECT_EQ(ComputeOceanCornerLodDelta(params, cut, OceanNodeKey{ 0, 3, 3 }), 0x2110u); // +X+Z は斜め lod2
		EXPECT_EQ(ComputeOceanCornerLodDelta(params, cut, OceanNodeKey{ 0, 2, 2 }), 0x0111u); // 外側 3 角は lod1
		EXPECT_EQ(ComputeOceanCornerLodDelta(params, cut, OceanNodeKey{ 2, 1, 1 }), 0u);      // 最粗 = 差なし
	}
}
