#pragma once
#include <ZnCore/Math/MathUtility.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

// 肌 SSS のプロファイルから CPU で求める値(Docs/Design/SubsurfaceScattering.md §8.6 / §8.9)。
//  - 平均自由行程 → Burley の拡散距離 d
//  - 分離型のぼかし(横 1 回・縦 1 回)の 1 次元の核
// GPU 側の式(Shaders: ZnShaders/Shading/Subsurface.slang)と同じプロファイルを CPU で積分する。
// 出典: Christensen & Burley 2015(正規化拡散)、Jimenez et al. 2015(分離型。事前積分した 1 次元の核)。
// ヘッダだけで完結させてある(純関数。テストから GPU 無しで確かめる)。
namespace zen
{
	/** 色チャネルごとの値(r, g, b)。 */
	using SubsurfaceRgb = std::array<float, 3>;

	/**
	* 平均自由行程 ℓ と代表アルベド A から Burley の拡散距離 d を求める(チャネルごと)。
	* d = ℓ / s(A)、s(A) = 3.5 + 100 (A − 0.33)^4(拡散平均自由行程の当てはめ式)。
	* A は画素のアルベドではなくプロファイルの代表値(画素ごとに変えるとテクスチャの模様でぼけ幅が揺れる)。
	*/
	[[nodiscard]] inline float BurleyDiffusionDistanceFromMeanFreePath(const float meanFreePath, const float albedo) noexcept
	{
		const float a{ std::clamp(albedo, 0.0f, 1.0f) - 0.33f };
		const float s{ 3.5f + 100.0f * a * a * a * a };
		return (std::max)(meanFreePath, 0.0f) / s;
	}

	[[nodiscard]] inline SubsurfaceRgb BurleyDiffusionDistanceFromMeanFreePath(const SubsurfaceRgb& meanFreePath, const SubsurfaceRgb& albedo) noexcept
	{
		return SubsurfaceRgb{
			BurleyDiffusionDistanceFromMeanFreePath(meanFreePath[0], albedo[0]),
			BurleyDiffusionDistanceFromMeanFreePath(meanFreePath[1], albedo[1]),
			BurleyDiffusionDistanceFromMeanFreePath(meanFreePath[2], albedo[2]) };
	}

	/**
	* 円盤上の Burley プロファイルの半径の逆 CDF(Subsurface.slang の SampleBurleyRadius と同じ閉形式)。
	* CDF(r) = 1 − ¼e^{−r/d} − ¾e^{−r/(3d)}。u ∈ [0, 1) → r。分離型の核の裾切り(最大半径)に使う。
	*/
	[[nodiscard]] inline double SampleBurleyRadiusCpu(const double d, double u) noexcept
	{
		u = 1.0 - u;
		const double g{ 1.0 + 4.0 * u * (2.0 * u + std::sqrt(1.0 + 4.0 * u * u)) };
		const double n{ std::pow(g, -1.0 / 3.0) };
		const double p{ g * n * n };
		const double c{ 1.0 + p + n };
		return 3.0 * std::log(c / (4.0 * u)) * d;
	}

	/** 上の逆関数の確認用: 半径 r までに入る割合。 */
	[[nodiscard]] inline double BurleyRadialCdf(const double r, const double d) noexcept
	{
		return 1.0 - 0.25 * std::exp(-r / d) - 0.75 * std::exp(-r / (3.0 * d));
	}

	/**
	* 2 次元の Burley プロファイル R(r) = (e^{−r/d} + e^{−r/(3d)}) / (8π d r) を 1 軸へ積分した周辺分布。
	* A(x) = ∫ R(√(x² + y²)) dy = (K0(|x|/d) + K0(|x|/(3d))) / (4π d)(K0 = 第 2 種変形ベッセル関数)。
	* 全区間の積分は 1。x → 0 で対数的に発散するが積分はできる(区間の積分は IntegrateBurleyMarginal を使う)。
	*/
	[[nodiscard]] inline double BurleyMarginal(const double x, const double d) noexcept
	{
		const double ax{ (std::max)(std::abs(x), 1e-12 * d) };
		return (std::cyl_bessel_k(0.0, ax / d) + std::cyl_bessel_k(0.0, ax / (3.0 * d))) / (4.0 * static_cast<double>(Math::Pi) * d);
	}

	/**
	* 周辺分布の区間 [a, b](0 ≤ a ≤ b)の積分。x = t² と置いて原点の対数特異点を消し、合成シンプソン則で求める。
	* 片側だけの値(左右対称なので全体では 2 倍)。
	*/
	[[nodiscard]] inline double IntegrateBurleyMarginal(const double a, const double b, const double d) noexcept
	{
		if (!(b > a))
		{
			return 0.0;
		}
		const double t0{ std::sqrt((std::max)(a, 0.0)) };
		const double t1{ std::sqrt(b) };
		constexpr int32_t kSteps{ 256 }; // 偶数
		const double h{ (t1 - t0) / static_cast<double>(kSteps) };
		const auto integrand = [d](const double t) noexcept
		{
			// A(t²) · 2t。t → 0 で K0(t²)·t → 0。
			return t <= 0.0 ? 0.0 : BurleyMarginal(t * t, d) * 2.0 * t;
		};
		double sum{ integrand(t0) + integrand(t1) };
		for (int32_t i{ 1 }; i < kSteps; ++i)
		{
			sum += integrand(t0 + h * static_cast<double>(i)) * ((i % 2) == 1 ? 4.0 : 2.0);
		}
		return sum * h / 3.0;
	}

	/** 分離型の核の 1 タップ。offset は中心からの距離(ワールド単位・片側)。weight は色チャネルごと。 */
	struct SubsurfaceSeparableTap final
	{
		float offsetWs{ 0.0f };
		SubsurfaceRgb weight{ 0.0f, 0.0f, 0.0f };
	};

	/**
	* 分離型の 1 次元の核(片側)。要素 0 = 中心、要素 i(1..tapsPerSide)= 片側の i 番目。使う側は中心を 1 回、
	* 各タップを左右対称に 2 回読む。重みは「中心 + 2 × 片側の和」がチャネルごとに 1 になるよう正規化済み
	* (一様な照度が変わらない)。
	*
	* - タップの位置は中心に密: offset_i = 最大半径 × (i / n)²。
	* - 重みは、隣のタップとの中点で区切った区間での周辺分布の積分(中心は [−b0, b0])。
	* - 最大半径は最も深く散乱するチャネルの d と maxRadiusU(円盤の裾切りと同じ意味)から決める。
	*
	* 核は(d, tapsPerSide, maxRadiusU)で決まる。位置が (i/n)² なので、タップ数が違えば位置も区間も別物。
	*/
	[[nodiscard]] inline std::vector<SubsurfaceSeparableTap> BuildSubsurfaceSeparableKernel(
		const SubsurfaceRgb& diffusionDistanceWs, const uint32_t tapsPerSide, const float maxRadiusU)
	{
		const uint32_t n{ (std::max)(tapsPerSide, 1u) };
		const double dMax{ static_cast<double>((std::max)({ diffusionDistanceWs[0], diffusionDistanceWs[1], diffusionDistanceWs[2], 1e-6f })) };
		const double radius{ SampleBurleyRadiusCpu(dMax, static_cast<double>(std::clamp(maxRadiusU, 0.5f, 0.995f))) };

		std::vector<double> offsets(n + 1);
		for (uint32_t i{ 0 }; i <= n; ++i)
		{
			const double t{ static_cast<double>(i) / static_cast<double>(n) };
			offsets[i] = radius * t * t;
		}

		std::vector<SubsurfaceSeparableTap> taps(n + 1);
		for (uint32_t i{ 0 }; i <= n; ++i)
		{
			taps[i].offsetWs = static_cast<float>(offsets[i]);
		}
		for (uint32_t channel{ 0 }; channel < 3; ++channel)
		{
			const double d{ static_cast<double>((std::max)(diffusionDistanceWs[channel], 1e-6f)) };
			std::vector<double> weights(n + 1);
			double total{ 0.0 };
			for (uint32_t i{ 0 }; i <= n; ++i)
			{
				// 区間の境界 = 隣のタップとの中点。最後のタップは最大半径まで。
				const double lower{ i == 0 ? 0.0 : 0.5 * (offsets[i - 1] + offsets[i]) };
				const double upper{ i == n ? radius : 0.5 * (offsets[i] + offsets[i + 1]) };
				const double oneSide{ IntegrateBurleyMarginal(lower, upper, d) };
				weights[i] = (i == 0) ? 2.0 * oneSide : oneSide; // 中心は [−b0, b0]
				total += (i == 0) ? weights[i] : 2.0 * weights[i]; // 片側のタップは左右で 2 回読まれる
			}
			for (uint32_t i{ 0 }; i <= n; ++i)
			{
				taps[i].weight[channel] = static_cast<float>(total > 0.0 ? weights[i] / total : (i == 0 ? 1.0 : 0.0));
			}
		}
		return taps;
	}
}
