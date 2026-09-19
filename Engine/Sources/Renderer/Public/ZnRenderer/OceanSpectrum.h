#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* FFT 海洋のスペクトル純関数(Passes/OceanSpectrum.slang の CPU ミラー。Docs/Design/Ocean.md §1)。
	* GPU と同式を C++ に持つ理由: 振幅上限の見積(ノード AABB / 量子化範囲)とテスト、将来の CPU 水面高さ
	* 評価(M3)。式を変えるときは両方を同時に変えること。
	*/
	inline constexpr float kOceanGravity{ 9.81f };
	inline constexpr float kOceanPi{ 3.14159265358979323846f };

	/**
	* H0 の振幅係数(GPU CsOceanInitialSpectrum と同値)。h0(k) = ξ·√Ph(k)·c、ξ = 実部/虚部が独立な標準正規。
	* 時間合成 h̃ = h0(k)e^{-iωt} + conj(h0(-k))e^{+iωt} の実信号分散は Σ_k E|h̃(k)|² = 4c²·ΣPh なので、
	* **c = 1/2 で分散 = ΣPh = スペクトルの 0 次モーメント m0(有義波高 Hs = 4√m0)**。
	* 旧 1/√2 は分散 2 倍 = Hs √2 倍(設計 1.2m が 1.7m)だった(2026-09-15 修正)。
	*/
	inline constexpr float kOceanInitialAmplitudeScale{ 0.5f };

	/** H0 生成の入力(これらのいずれかが変わると H0 再生成)。
	* kMin/kMax = 波数帯域の窓(カスケード分割用)。ハード分割 = カスケード間でエネルギーが二重計上されない。 */
	struct OceanSpectrumSettings final
	{
		uint32_t resolution{ 256 };
		uint32_t seed{ 0 };
		float patchLength{ 256.0f };
		float windSpeed{ 8.0f };
		float windDirX{ 1.0f };
		float windDirZ{ 0.0f };
		float fetch{ 100000.0f };
		float kMin{ 0.0f };
		float kMax{ 1.0e9f };
		float swell{ 0.5f };            // うねり 0..1(長波の方向集中 + うねり成分 Hs = 1.2m × swell。GPU 側と同式)
		float swellWavelength{ 200.0f }; // うねり成分のピーク波長(m)
		float swellDirX{ 1.0f };         // うねりの進行方向(単位ベクトル)
		float swellDirZ{ 0.0f };

		[[nodiscard]] bool operator==(const OceanSpectrumSettings&) const noexcept = default;
	};

	/** lnΓ(x)(Stirling + 1/(12x) − 1/(360x³)。x ≥ 1 で相対誤差 < 1e-6)。GPU OceanLogGamma と同式。 */
	[[nodiscard]] inline float OceanLogGamma(const float x) noexcept
	{
		const float inv{ 1.0f / x };
		return (x - 0.5f) * std::log(x) - x + 0.91893853f + inv * (1.0f / 12.0f - inv * inv * (1.0f / 360.0f));
	}

	/**
	* 方向分布 D(θ,ω) = Q(s) cos^{2s}((θ-θw)/2)(Hasselmann 1980 型の周波数依存 s + うねり項。Horvath 2015)。
	* GPU OceanDirectionalSpread と同式。∫D dθ = 1(Q(s) = 4^s Γ(s+1)² / (2π Γ(2s+1)))。
	*/
	/** Q(s) cos^{2s}(θ/2)(正規化済み)。GPU OceanCosPowSpread と同式。 */
	[[nodiscard]] inline float OceanCosPowSpread(const float cosTheta, const float s) noexcept
	{
		const float halfCos{ (std::max)(0.5f + 0.5f * cosTheta, 0.0f) };
		const float lnQ{ s * 1.38629436f + 2.0f * OceanLogGamma(s + 1.0f) - OceanLogGamma(2.0f * s + 1.0f) - 1.83787707f };
		return std::exp(lnQ) * std::pow(halfCos, s);
	}

	[[nodiscard]] inline float OceanDirectionalSpread(const float cosTheta, const float omega, const float omegaPeak,
		const float windSpeed, const float swell) noexcept
	{
		const float ratio{ omega / omegaPeak };
		float s{ omega <= omegaPeak
			? 6.97f * std::pow(ratio, 4.06f)
			: 9.77f * std::pow(ratio, -2.33f - 1.45f * (windSpeed * omegaPeak / kOceanGravity - 1.17f)) };
		s += 16.0f * std::tanh(1.0f / ratio) * swell * swell;
		s = std::clamp(s, 0.0f, 100.0f);
		return OceanCosPowSpread(cosTheta, s);
	}

	/**
	* うねり成分(遠方の嵐から届いた長周期波)。S_s(ω) = (Hs²/16) N(ω; ωs, 0.08ωs)、Hs = 1.2m × swell、
	* ωs = √(g·2π/λs)、方向は swellDir 周りの cos^{60}(θ/2)。GPU OceanSwellVariance と同式。
	*/
	[[nodiscard]] inline float OceanSwellVariance(const float kx, const float kz, const OceanSpectrumSettings& s) noexcept
	{
		const float kLen{ std::sqrt(kx * kx + kz * kz) };
		if (kLen < 1e-6f || s.swell <= 0.0f || s.swellWavelength <= 1.0f || s.patchLength <= 0.0f
			|| kLen < s.kMin || kLen >= s.kMax)
		{
			return 0.0f;
		}
		const float g{ kOceanGravity };
		const float omega{ std::sqrt(g * kLen) };
		const float omegaSwell{ std::sqrt(g * 2.0f * kOceanPi / s.swellWavelength) };
		const float sigma{ 0.08f * omegaSwell };
		const float hs{ 1.2f * s.swell };
		const float x{ (omega - omegaSwell) / sigma };
		const float spectrum{ (hs * hs / 16.0f) * std::exp(-0.5f * x * x) / (sigma * 2.50662827f) };
		const float cosTheta{ (kx * s.swellDirX + kz * s.swellDirZ) / kLen };
		const float d{ OceanCosPowSpread(cosTheta, 30.0f) };
		const float dOmegaDk{ g / (2.0f * omega) };
		const float deltaK{ 2.0f * kOceanPi / s.patchLength };
		return spectrum * d * dOmegaDk / kLen * deltaK * deltaK;
	}

	/** JONSWAP × 方向分布 → k 格子の分散 Ph(k)(Δk² 込み)。GPU OceanJonswapVariance と同式。 */
	[[nodiscard]] inline float OceanJonswapVariance(const float kx, const float kz, const OceanSpectrumSettings& s) noexcept
	{
		const float kLen{ std::sqrt(kx * kx + kz * kz) };
		if (kLen < 1e-6f || s.windSpeed <= 0.0f || s.fetch <= 0.0f || s.patchLength <= 0.0f
			|| kLen < s.kMin || kLen >= s.kMax)
		{
			return 0.0f;
		}
		const float g{ kOceanGravity };
		const float omega{ std::sqrt(g * kLen) };
		const float dimensionless{ s.windSpeed * s.windSpeed / (s.fetch * g) };
		const float alpha{ 0.076f * std::pow(dimensionless, 0.22f) };
		const float omegaPeak{ 22.0f * std::pow(g * g / (s.windSpeed * s.fetch), 1.0f / 3.0f) };
		const float sigma{ omega <= omegaPeak ? 0.07f : 0.09f };
		const float r{ std::exp(-(omega - omegaPeak) * (omega - omegaPeak) / (2.0f * sigma * sigma * omegaPeak * omegaPeak)) };
		const float gamma{ 3.3f };
		const float spectrum{ alpha * g * g / std::pow(omega, 5.0f) * std::exp(-1.25f * std::pow(omegaPeak / omega, 4.0f)) * std::pow(gamma, r) };
		const float cosTheta{ (kx * s.windDirX + kz * s.windDirZ) / kLen };
		const float d{ OceanDirectionalSpread(cosTheta, omega, omegaPeak, s.windSpeed, s.swell) };
		const float dOmegaDk{ g / (2.0f * omega) };
		const float deltaK{ 2.0f * kOceanPi / s.patchLength };
		return spectrum * d * dOmegaDk / kLen * deltaK * deltaK;
	}

	/** 風波 + うねりの合計分散(H0 が使う総量。GPU の CsOceanInitialSpectrum と同じ和)。 */
	[[nodiscard]] inline float OceanTotalVariance(const float kx, const float kz, const OceanSpectrumSettings& s) noexcept
	{
		return OceanJonswapVariance(kx, kz, s) + OceanSwellVariance(kx, kz, s);
	}

	/** texel (n, m) → 波数ベクトル(GPU OceanWaveVector と同式)。 */
	inline void OceanWaveVector(const uint32_t n, const uint32_t m, const OceanSpectrumSettings& s, float& outKx, float& outKz) noexcept
	{
		const float scale{ 2.0f * kOceanPi / s.patchLength };
		outKx = (static_cast<float>(n) - static_cast<float>(s.resolution) * 0.5f) * scale;
		outKz = (static_cast<float>(m) - static_cast<float>(s.resolution) * 0.5f) * scale;
	}

	/** 分散スペクトルの積分から得る振幅上限(6σ)。amplitude / choppiness 倍率は含まない。
	* 4σ では不足: N² 標本の場全体では P(|h|>4σ)≈6e-5/点 × 65536 点 ≈ 毎フレーム数テクセルが超過し、
	* int16 量子化クランプで最高波頭が平坦化する。6σ 超えは実質ゼロで、量子化ステップは 0.1mm 級のまま。 */
	struct OceanAmplitudeBounds final
	{
		float height{ 0.0f };     // |h| の上限(m)
		float horizontal{ 0.0f }; // |Dx|, |Dz| の上限(m。λ=1 のとき)
	};

	[[nodiscard]] inline OceanAmplitudeBounds EstimateOceanAmplitudeBounds(const OceanSpectrumSettings& s) noexcept
	{
		double varH{ 0.0 };
		double varX{ 0.0 };
		double varZ{ 0.0 };
		for (uint32_t m = 0; m < s.resolution; ++m)
		{
			for (uint32_t n = 0; n < s.resolution; ++n)
			{
				float kx{ 0.0f };
				float kz{ 0.0f };
				OceanWaveVector(n, m, s, kx, kz);
				const float ph{ OceanTotalVariance(kx, kz, s) };
				const float kLen{ std::sqrt(kx * kx + kz * kz) };
				varH += ph;
				if (kLen > 1e-6f && n != 0 && m != 0)
				{
					varX += ph * (kx / kLen) * (kx / kLen);
					varZ += ph * (kz / kLen) * (kz / kLen);
				}
			}
		}
		// 実信号 h(x) の分散 = ΣPh(kOceanInitialAmplitudeScale の正規化。横変位も同じ係数)。
		// 上限 = 6σ(4σ だと N² 標本で毎フレーム数点がクランプされる)。
		OceanAmplitudeBounds bounds{};
		bounds.height = 6.0f * static_cast<float>(std::sqrt(varH));
		bounds.horizontal = 6.0f * static_cast<float>(std::sqrt((std::max)(varX, varZ)));
		return bounds;
	}

	/**
	* 遠景の有効 roughness 用: mip m(2^m テクセルの box 平均)で**失われる**傾き分散の表。
	* 傾き ∂h/∂x, ∂h/∂z の分散は Σ_k Ph(k)·k_x², Σ_k Ph(k)·k_z²(振幅倍率 A は含まない = 呼び側が A² を掛ける)。
	* box 平均の周波数応答 B_m(k) = sinc(kx·w/2)·sinc(kz·w/2)(w = 2^m·L/N)で解像された分散を引いた残りが
	* residual[m]。PS は自分が読んだ mip(スクリーン微分から決まる)でこの表を引き、未解像の波の傾き分散を
	* GGX の α² に足す(LEAN/Toksvig と同じ考え方 = 遠景で mip 平均が法線を平坦化するぶんを roughness へ)。
	* mip 0 は残差 0(テクセルそのものを読む)。表の長さ kOceanSlopeTableMips を超える mip は total。
	*/
	inline constexpr uint32_t kOceanSlopeTableMips{ 10 };

	/** 傾き分散は**風向の枝(along)と直交(across)**に分けて持つ(鏡面の風向依存 = 太陽の道が風向に細長くなる)。 */
	struct OceanSlopeResidualTable final
	{
		float residualAlong[kOceanSlopeTableMips]{};  // 風下軸の未解像傾き分散
		float residualAcross[kOceanSlopeTableMips]{}; // 直交軸
		float total{ 0.0f };                          // 両軸合計(全 mip で失われる量)
	};

	[[nodiscard]] inline OceanSlopeResidualTable EstimateOceanSlopeResidual(const OceanSpectrumSettings& s) noexcept
	{
		double totalAlong{ 0.0 };
		double totalAcross{ 0.0 };
		double resolvedAlong[kOceanSlopeTableMips]{};
		double resolvedAcross[kOceanSlopeTableMips]{};
		const double texel{ static_cast<double>(s.patchLength) / static_cast<double>(s.resolution) };
		const auto sinc{ [](const double x) { return std::fabs(x) < 1e-6 ? 1.0 : std::sin(x) / x; } };
		// 風向の枝: along = k·ŵ、across = k×ŵ(∂h/∂along の分散 = Σ Ph k_along²)。
		const double wx{ s.windDirX };
		const double wz{ s.windDirZ };
		for (uint32_t m = 0; m < s.resolution; ++m)
		{
			for (uint32_t n = 0; n < s.resolution; ++n)
			{
				float kx{ 0.0f };
				float kz{ 0.0f };
				OceanWaveVector(n, m, s, kx, kz);
				const double ph{ static_cast<double>(OceanTotalVariance(kx, kz, s)) };
				if (ph <= 0.0 || n == 0 || m == 0)
				{
					continue; // Nyquist 行は GPU 側で k 乗数 0(OceanSpectrum.slang)= 傾きに寄与しない
				}
				const double kAlong{ kx * wx + kz * wz };
				const double kAcross{ kx * wz - kz * wx };
				const double slopeAlong{ ph * kAlong * kAlong };
				const double slopeAcross{ ph * kAcross * kAcross };
				totalAlong += slopeAlong;
				totalAcross += slopeAcross;
				for (uint32_t mip = 0; mip < kOceanSlopeTableMips; ++mip)
				{
					const double w{ static_cast<double>(1u << mip) * texel };
					const double b{ sinc(kx * w * 0.5) * sinc(kz * w * 0.5) };
					resolvedAlong[mip] += slopeAlong * b * b;
					resolvedAcross[mip] += slopeAcross * b * b;
				}
			}
		}
		OceanSlopeResidualTable table{};
		table.total = static_cast<float>(totalAlong + totalAcross);
		for (uint32_t mip = 0; mip < kOceanSlopeTableMips; ++mip)
		{
			table.residualAlong[mip] = static_cast<float>((std::max)(totalAlong - resolvedAlong[mip], 0.0));
			table.residualAcross[mip] = static_cast<float>((std::max)(totalAcross - resolvedAcross[mip], 0.0));
		}
		table.residualAlong[0] = 0.0f;
		table.residualAcross[0] = 0.0f;
		return table;
	}

	/**
	* 振幅上限と傾き分散表を **1 パス**で見積もる(UpdateBounds 用)。Ph(k) の評価(pow/exp ×2 種)を texel ごとに
	* 1 回にし、box 平均の応答 sinc(kx·w/2)·sinc(kz·w/2) は軸別の表(N × mips)に分離して積で引く =
	* 個別関数 2 本を呼ぶより 3〜4 倍速い(N=512・4 カスケードで設定変更のたびに数百 ms 止まっていた)。
	* 結果は EstimateOceanAmplitudeBounds / EstimateOceanSlopeResidual と同一(それらは検証用に残す)。
	*/
	struct OceanSpectrumStatistics final
	{
		OceanAmplitudeBounds bounds{};
		OceanSlopeResidualTable slope{};
	};

	[[nodiscard]] inline OceanSpectrumStatistics EstimateOceanSpectrumStatistics(const OceanSpectrumSettings& s)
	{
		OceanSpectrumStatistics out{};
		const uint32_t n{ s.resolution };
		if (n == 0 || s.patchLength <= 0.0f)
		{
			return out;
		}
		const double texel{ static_cast<double>(s.patchLength) / static_cast<double>(n) };
		const auto sinc{ [](const double x) { return std::fabs(x) < 1e-6 ? 1.0 : std::sin(x) / x; } };
		// 軸別 sinc 表: axis[i * mips + mip] = sinc(k_i · 2^mip · texel / 2)(kx と kz は同じ格子なので 1 本で共用)。
		std::vector<double> axisSinc(static_cast<size_t>(n) * kOceanSlopeTableMips);
		const float scale{ 2.0f * kOceanPi / s.patchLength };
		for (uint32_t i = 0; i < n; ++i)
		{
			const double k{ (static_cast<double>(i) - static_cast<double>(n) * 0.5) * scale };
			for (uint32_t mip = 0; mip < kOceanSlopeTableMips; ++mip)
			{
				axisSinc[static_cast<size_t>(i) * kOceanSlopeTableMips + mip] = sinc(k * static_cast<double>(1u << mip) * texel * 0.5);
			}
		}
		double varH{ 0.0 };
		double varX{ 0.0 };
		double varZ{ 0.0 };
		double totalAlong{ 0.0 };
		double totalAcross{ 0.0 };
		double resolvedAlong[kOceanSlopeTableMips]{};
		double resolvedAcross[kOceanSlopeTableMips]{};
		const double wx{ s.windDirX };
		const double wz{ s.windDirZ };
		for (uint32_t m = 0; m < n; ++m)
		{
			for (uint32_t i = 0; i < n; ++i)
			{
				float kx{ 0.0f };
				float kz{ 0.0f };
				OceanWaveVector(i, m, s, kx, kz);
				const float ph{ OceanTotalVariance(kx, kz, s) };
				if (ph <= 0.0f)
				{
					continue;
				}
				varH += ph;
				const float kLen{ std::sqrt(kx * kx + kz * kz) };
				if (kLen > 1e-6f && i != 0 && m != 0)
				{
					varX += ph * (kx / kLen) * (kx / kLen);
					varZ += ph * (kz / kLen) * (kz / kLen);
					const double kAlong{ kx * wx + kz * wz };
					const double kAcross{ kx * wz - kz * wx };
					const double slopeAlong{ ph * kAlong * kAlong };
					const double slopeAcross{ ph * kAcross * kAcross };
					totalAlong += slopeAlong;
					totalAcross += slopeAcross;
					const double* sx{ &axisSinc[static_cast<size_t>(i) * kOceanSlopeTableMips] };
					const double* sz{ &axisSinc[static_cast<size_t>(m) * kOceanSlopeTableMips] };
					for (uint32_t mip = 0; mip < kOceanSlopeTableMips; ++mip)
					{
						const double b{ sx[mip] * sz[mip] };
						resolvedAlong[mip] += slopeAlong * b * b;
						resolvedAcross[mip] += slopeAcross * b * b;
					}
				}
			}
		}
		out.bounds.height = 6.0f * static_cast<float>(std::sqrt(varH));
		out.bounds.horizontal = 6.0f * static_cast<float>(std::sqrt((std::max)(varX, varZ)));
		out.slope.total = static_cast<float>(totalAlong + totalAcross);
		for (uint32_t mip = 0; mip < kOceanSlopeTableMips; ++mip)
		{
			out.slope.residualAlong[mip] = static_cast<float>((std::max)(totalAlong - resolvedAlong[mip], 0.0));
			out.slope.residualAcross[mip] = static_cast<float>((std::max)(totalAcross - resolvedAcross[mip], 0.0));
		}
		out.slope.residualAlong[0] = 0.0f;
		out.slope.residualAcross[0] = 0.0f;
		return out;
	}

	/** 決定的 hash(GPU OceanHashUint と同式)。 */
	[[nodiscard]] inline uint32_t OceanHashUint(uint32_t x) noexcept
	{
		x ^= x >> 16;
		x *= 0x7feb352du;
		x ^= x >> 15;
		x *= 0x846ca68bu;
		x ^= x >> 16;
		return x;
	}
}
