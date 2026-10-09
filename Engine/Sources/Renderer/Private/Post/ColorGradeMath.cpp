#include <ZnRenderer/PostProcess/ColorGradeMath.h>
#include <ZnCore/Math/MathUtility.h>
#include <algorithm>
#include <cmath>

namespace zen::colorgrade
{
	namespace
	{
		// AP1(ACES の作業原色)⇔ XYZ と Rec.709 ⇔ XYZ(原色と白の色度から決まる公開の値)。
		constexpr Matrix3 kAp1ToXyz{
			0.6624541811f, 0.1340042065f, 0.1561876870f,
			0.2722287168f, 0.6740817658f, 0.0536895174f,
			-0.0055746495f, 0.0040607335f, 1.0103391003f };
		constexpr Matrix3 kXyzToAp1{
			1.6410233797f, -0.3248032942f, -0.2364246952f,
			-0.6636628587f, 1.6153315917f, 0.0167563477f,
			0.0117218943f, -0.0082844420f, 0.9883948585f };
		constexpr Matrix3 kRec709ToXyz{
			0.4123908f, 0.3575843f, 0.1804808f,
			0.2126390f, 0.7151687f, 0.0721923f,
			0.0193308f, 0.1191948f, 0.9505322f };
		constexpr Matrix3 kXyzToRec709{
			3.2409699f, -1.5373832f, -0.4986108f,
			-0.9692436f, 1.8759675f, 0.0415551f,
			0.0556301f, -0.2039770f, 1.0569715f };
		// Bradford の錐体応答(XYZ → LMS)とその逆。
		constexpr Matrix3 kBradford{
			0.8951f, 0.2664f, -0.1614f,
			-0.7502f, 1.7135f, 0.0367f,
			0.0389f, -0.0685f, 1.0296f };
		constexpr Matrix3 kBradfordInverse{
			0.9869929f, -0.1470543f, 0.1599627f,
			0.4323053f, 0.5183603f, 0.0492912f,
			-0.0085287f, 0.0400428f, 0.9684867f };
		// AP1 の輝度の重み(AP1 → XYZ の Y 行)。
		constexpr Float3 kAp1Luma{ 0.2722287168f, 0.6740817658f, 0.0536895174f };

		[[nodiscard]] Float3 XyToXyz(const float x, const float y) noexcept
		{
			return Float3{ x / y, 1.0f, (1.0f - x - y) / y };
		}

		/** 白 from を白 to へ写す XYZ の 3×3(Bradford)。 */
		[[nodiscard]] Matrix3 BradfordAdapt(const Float3& fromXyz, const Float3& toXyz) noexcept
		{
			const Float3 from{ Transform(kBradford, fromXyz) };
			const Float3 to{ Transform(kBradford, toXyz) };
			const Matrix3 scale{ to[0] / from[0], 0, 0, 0, to[1] / from[1], 0, 0, 0, to[2] / from[2] };
			return Multiply(kBradfordInverse, Multiply(scale, kBradford));
		}

		/** 黒体の軌跡上の CIE 1960 uv(Krystek 1985 の有理式近似。1000〜15000 K)。 */
		void PlanckianUv(const double t, double& u, double& v) noexcept
		{
			u = (0.860117757 + 1.54118254e-4 * t + 1.28641212e-7 * t * t) / (1.0 + 8.42420235e-4 * t + 7.08145163e-7 * t * t);
			v = (0.317398726 + 4.22806245e-5 * t + 4.20481691e-8 * t * t) / (1.0 - 2.89741816e-5 * t + 1.61456053e-7 * t * t);
		}

		/** 色温度・ティントの白の xy。ティントは軌跡の接線に直交する向き(正 = 緑側 = v が増える向き)へ Δuv = tint / 100 × 0.02。 */
		void WhiteXy(const float temperature, const float tint, float& x, float& y) noexcept
		{
			const double t{ std::clamp(static_cast<double>(temperature), 1000.0, 15000.0) };
			double u{ 0.0 };
			double v{ 0.0 };
			PlanckianUv(t, u, v);
			double u1{ 0.0 };
			double v1{ 0.0 };
			PlanckianUv(t + 1.0, u1, v1);
			double du{ u1 - u };
			double dv{ v1 - v };
			const double length{ std::sqrt(du * du + dv * dv) };
			du /= length;
			dv /= length;
			// 接線 (du, dv) に直交し v が増える向きの法線。
			double nu{ -dv };
			double nv{ du };
			if (nv < 0.0)
			{
				nu = -nu;
				nv = -nv;
			}
			const double shift{ static_cast<double>(tint) / 100.0 * 0.02 };
			u += nu * shift;
			v += nv * shift;
			const double denominator{ 2.0 * u - 8.0 * v + 4.0 };
			x = static_cast<float>(3.0 * u / denominator);
			y = static_cast<float>(2.0 * v / denominator);
		}
	}

	float AcesCctEncode(const float linear) noexcept
	{
		if (linear <= 0.0078125f)
		{
			return 10.5402377416545f * linear + 0.0729055341958355f;
		}
		return (std::log2(linear) + 9.72f) / 17.52f;
	}

	float AcesCctDecode(const float cct) noexcept
	{
		if (cct <= 0.155251141552511f)
		{
			return (cct - 0.0729055341958355f) / 10.5402377416545f;
		}
		return std::exp2((std::min)(cct, 1.468f) * 17.52f - 9.72f); // 1.468 ≒ half の最大 65504(無限大を作らない)
	}

	Matrix3 Multiply(const Matrix3& a, const Matrix3& b) noexcept
	{
		Matrix3 r{};
		for (int32_t row{ 0 }; row < 3; ++row)
		{
			for (int32_t col{ 0 }; col < 3; ++col)
			{
				r[row * 3 + col] = a[row * 3 + 0] * b[0 * 3 + col] + a[row * 3 + 1] * b[1 * 3 + col] + a[row * 3 + 2] * b[2 * 3 + col];
			}
		}
		return r;
	}

	Float3 Transform(const Matrix3& m, const Float3& v) noexcept
	{
		return Float3{ m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
			m[6] * v[0] + m[7] * v[1] + m[8] * v[2] };
	}

	Matrix3 Rec709ToAp1() noexcept
	{
		const Matrix3 d65ToD60{ BradfordAdapt(XyToXyz(0.3127f, 0.3290f), XyToXyz(0.32168f, 0.33767f)) };
		return Multiply(kXyzToAp1, Multiply(d65ToD60, kRec709ToXyz));
	}

	Matrix3 Ap1ToRec709() noexcept
	{
		const Matrix3 d60ToD65{ BradfordAdapt(XyToXyz(0.32168f, 0.33767f), XyToXyz(0.3127f, 0.3290f)) };
		return Multiply(kXyzToRec709, Multiply(d60ToD65, kAp1ToXyz));
	}

	Matrix3 WhiteBalanceAp1(const float temperature, const float tint) noexcept
	{
		if (temperature == 6500.0f && tint == 0.0f)
		{
			return Matrix3{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
		}
		float sx{ 0.0f };
		float sy{ 0.0f };
		WhiteXy(temperature, tint, sx, sy);
		float rx{ 0.0f };
		float ry{ 0.0f };
		WhiteXy(6500.0f, 0.0f, rx, ry);
		const Matrix3 adapt{ BradfordAdapt(XyToXyz(sx, sy), XyToXyz(rx, ry)) };
		return Multiply(kXyzToAp1, Multiply(adapt, kAp1ToXyz));
	}

	ColorGradeGpuConstants MakeGpuConstants(const ColorGradingParams& source) noexcept
	{
		ColorGradeGpuConstants c{};
		const ColorGradingParams p{ source.Sanitized() };
		if (!p.IsActive())
		{
			return c;
		}
		c.enabled = 1;
		const Matrix3 in{ Multiply(WhiteBalanceAp1(p.temperature, p.tint), Rec709ToAp1()) };
		const Matrix3 out{ Ap1ToRec709() };
		float* const inRows[3]{ c.inRow0, c.inRow1, c.inRow2 };
		float* const outRows[3]{ c.outRow0, c.outRow1, c.outRow2 };
		for (int32_t row{ 0 }; row < 3; ++row)
		{
			for (int32_t col{ 0 }; col < 3; ++col)
			{
				inRows[row][col] = in[row * 3 + col];
				outRows[row][col] = out[row * 3 + col];
			}
			inRows[row][3] = 0.0f;
			outRows[row][3] = 0.0f;
		}
		// ホイール = (r, g, b, master)。Lift / Gamma / Offset は c + master、Gain は c × master。
		const float liftRgb[3]{ p.lift.GetX(), p.lift.GetY(), p.lift.GetZ() };
		const float gammaRgb[3]{ p.gamma.GetX(), p.gamma.GetY(), p.gamma.GetZ() };
		const float gainRgb[3]{ p.gain.GetX(), p.gain.GetY(), p.gain.GetZ() };
		const float offsetRgb[3]{ p.offset.GetX(), p.offset.GetY(), p.offset.GetZ() };
		for (int32_t channel{ 0 }; channel < 3; ++channel)
		{
			c.lift[channel] = liftRgb[channel] + p.lift.GetW();
			c.gammaExponent[channel] = std::exp2(-(gammaRgb[channel] + p.gamma.GetW()));
			c.gain[channel] = gainRgb[channel] * p.gain.GetW();
			c.offset[channel] = offsetRgb[channel] + p.offset.GetW();
		}
		c.contrast = p.contrast;
		c.pivot = p.pivot;
		c.saturation = p.saturation;
		const float radians{ Math::DegreesToRadians(p.hue) };
		c.hueCos = std::cos(radians);
		c.hueSin = std::sin(radians);
		return c;
	}

	Float3 GradeAcesCct(const ColorGradeGpuConstants& c, const Float3& cct) noexcept
	{
		Float3 x{ cct };
		for (int32_t i{ 0 }; i < 3; ++i)
		{
			float v{ x[i] + c.offset[i] };
			v = v + c.lift[i] * (1.0f - v);
			v = v * c.gain[i];
			v = std::copysign(std::pow(std::abs(v), c.gammaExponent[i]), v);
			v = (v - c.pivot) * c.contrast + c.pivot;
			x[i] = v;
		}
		// 彩度・色相: 輝度(AP1 の Y の重み)を軸に、色差を灰色の軸 (1,1,1)/√3 まわりに回して saturation 倍する。
		const float luma{ x[0] * kAp1Luma[0] + x[1] * kAp1Luma[1] + x[2] * kAp1Luma[2] };
		const Float3 chroma{ x[0] - luma, x[1] - luma, x[2] - luma };
		const float k{ 0.57735026919f };
		const float cosT{ c.hueCos };
		const float sinT{ c.hueSin };
		const float dot{ (chroma[0] + chroma[1] + chroma[2]) * k };
		const Float3 cross{ k * (chroma[2] - chroma[1]), k * (chroma[0] - chroma[2]), k * (chroma[1] - chroma[0]) }; // 軸 × 色差
		Float3 rotated{};
		for (int32_t i{ 0 }; i < 3; ++i)
		{
			rotated[i] = chroma[i] * cosT + cross[i] * sinT + k * dot * (1.0f - cosT);
		}
		return Float3{ luma + rotated[0] * c.saturation, luma + rotated[1] * c.saturation, luma + rotated[2] * c.saturation };
	}

	Float3 ApplyColorGradeReference(const ColorGradeGpuConstants& c, const Float3& rec709) noexcept
	{
		if (c.enabled == 0)
		{
			return rec709;
		}
		const Matrix3 in{ c.inRow0[0], c.inRow0[1], c.inRow0[2], c.inRow1[0], c.inRow1[1], c.inRow1[2], c.inRow2[0], c.inRow2[1], c.inRow2[2] };
		const Matrix3 out{ c.outRow0[0], c.outRow0[1], c.outRow0[2], c.outRow1[0], c.outRow1[1], c.outRow1[2], c.outRow2[0], c.outRow2[1],
			c.outRow2[2] };
		const Float3 ap1{ Transform(in, rec709) };
		const Float3 graded{ GradeAcesCct(c, Float3{ AcesCctEncode(ap1[0]), AcesCctEncode(ap1[1]), AcesCctEncode(ap1[2]) }) };
		return Transform(out, Float3{ AcesCctDecode(graded[0]), AcesCctDecode(graded[1]), AcesCctDecode(graded[2]) });
	}
}
