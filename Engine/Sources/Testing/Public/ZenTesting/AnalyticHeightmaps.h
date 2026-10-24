#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen::test::analytic
{
	/**
	* 解析ハイトマップ(地形 cook・物理・描画のテストの入力と正解)。式から生成するので外部データは要らない。
	*
	* 元は Blender で書き出した 513² の r16 と OBJ(E:\analytic_heightmaps)を読んでいた。r16 は round(h × 65535)、
	* OBJ の頂点の高さは r16 の値 / 65535 × 100 を小数 6 桁で書いたもの(2026-09-30 に全 6 形状で一致を確認:
	* r16 は差 0、OBJ は差 5e-8 以下)なので、ここで同じ値を作る。
	*
	* 座標: u = column / 512、v = row / 512、x = 2u - 1、z = 2v - 1。サンプル間隔 0.5m、高さ = h × 100m。
	* 三角形の対角は (x,z)→(x+1,z+1)。
	*/
	inline constexpr uint32_t kWidth{ 513 };
	inline constexpr float kSampleSpacing{ 0.5f };
	inline constexpr float kHeightScale{ 100.0f };

	enum class Shape : uint8_t
	{
		Plane,   // h = 0.5
		Slope,   // h = u
		Sine,    // h = 0.5 + 0.5 sin(2π·4·u)
		Pyramid, // h = max(0, 1 - max(|x|, |z|))
		Saddle,  // h = 0.5 + 0.5 (x² - z²)
		Step,    // h = 0 (u < 0.5) / 1
	};

	inline constexpr Shape kAllShapes[]{ Shape::Plane, Shape::Slope, Shape::Sine, Shape::Pyramid, Shape::Saddle, Shape::Step };

	[[nodiscard]] constexpr const char* ShapeName(const Shape shape) noexcept
	{
		switch (shape)
		{
		case Shape::Plane: return "plane";
		case Shape::Slope: return "slope";
		case Shape::Sine: return "sine";
		case Shape::Pyramid: return "pyramid";
		case Shape::Saddle: return "saddle";
		case Shape::Step: return "step";
		}
		return "?";
	}

	/** 正規化した高さ [0,1](double で評価 = 書き出し時と同じ丸めになる)。 */
	[[nodiscard]] inline double NormalizedHeight(const Shape shape, const double u, const double v) noexcept
	{
		const double x{ 2.0 * u - 1.0 };
		const double z{ 2.0 * v - 1.0 };
		constexpr double kPi{ 3.14159265358979323846 };
		switch (shape)
		{
		case Shape::Plane: return 0.5;
		case Shape::Slope: return u;
		case Shape::Sine: return 0.5 + 0.5 * std::sin(2.0 * kPi * 4.0 * u);
		case Shape::Pyramid: return (std::max)(0.0, 1.0 - (std::max)(std::abs(x), std::abs(z)));
		case Shape::Saddle: return 0.5 + 0.5 * (x * x - z * z);
		case Shape::Step: return u < 0.5 ? 0.0 : 1.0;
		}
		return 0.0;
	}

	/** r16 のサンプル [row * 513 + col] = round(h × 65535)。 */
	[[nodiscard]] inline std::vector<uint16_t> GenerateR16(const Shape shape)
	{
		std::vector<uint16_t> samples(static_cast<size_t>(kWidth) * kWidth);
		for (uint32_t row{ 0 }; row < kWidth; ++row)
		{
			for (uint32_t col{ 0 }; col < kWidth; ++col)
			{
				const double h{ NormalizedHeight(shape, col / double{ kWidth - 1 }, row / double{ kWidth - 1 }) };
				samples[static_cast<size_t>(row) * kWidth + col] = static_cast<uint16_t>(std::lround(std::clamp(h, 0.0, 1.0) * 65535.0));
			}
		}
		return samples;
	}

	/** r16 ファイルと同じバイト列(little-endian u16。cook の入力 = DecodeTerrainHeightSource 用)。 */
	[[nodiscard]] inline std::vector<std::byte> ToR16Bytes(const std::vector<uint16_t>& samples)
	{
		std::vector<std::byte> bytes(samples.size() * 2);
		for (size_t i{ 0 }; i < samples.size(); ++i)
		{
			bytes[i * 2] = static_cast<std::byte>(samples[i] & 0xFFu);
			bytes[i * 2 + 1] = static_cast<std::byte>(samples[i] >> 8);
		}
		return bytes;
	}

	/** 正解の高さ(m)[row * 513 + col] = サンプル / 65535 × 100(元の OBJ の頂点の高さと同じ値)。 */
	[[nodiscard]] inline std::vector<float> ReferenceHeights(const std::vector<uint16_t>& samples)
	{
		std::vector<float> heights(samples.size());
		for (size_t i{ 0 }; i < samples.size(); ++i)
		{
			heights[i] = static_cast<float>(samples[i]) / 65535.0f * kHeightScale;
		}
		return heights;
	}
}
