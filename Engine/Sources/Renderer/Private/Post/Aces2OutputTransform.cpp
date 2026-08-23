// ACES 2.0 出力変換のパラメータ生成 + CPU リファレンス。
// 移植元: OpenColorIO src/OpenColorIO/ops/fixedfunction/ACES2/Transform.cpp(BSD-3-Clause,
// Copyright Contributors to the OpenColorIO Project)。ACES 2.0 リファレンス CTL(ampas/aces-core)と同値。
// 名前は移植元に寄せてある(照合しやすさ優先)。GPU 版 = AcesTonemap.slang(同じ式・同じ表)。
#include "Aces2OutputTransform.h"
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Math/MathUtility.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace zen::aces2
{
	namespace
	{
		using f2 = std::array<float, 2>;
		using f3 = std::array<float, 3>;
		using m33 = std::array<float, 9>; // 行優先

		struct Chromaticity { float x, y; };
		struct Primaries { Chromaticity red, green, blue, white; };

		// ---- 定数(移植元 Common.h)。 ----
		constexpr float kHueLimit{ 360.0f };
		constexpr float kReferenceLuminance{ 100.0f };
		constexpr float kL_A{ 100.0f };
		constexpr float kY_b{ 20.0f };
		constexpr f3 kSurround{ 0.9f, 0.59f, 0.9f }; // dim
		constexpr float kJScale{ 100.0f };
		constexpr float kCamNlOffset{ 0.2713f * 100.0f };
		constexpr float kCamNlScale{ 4.0f * 100.0f };

		constexpr float kChromaCompress{ 2.4f };
		constexpr float kChromaCompressFact{ 3.3f };
		constexpr float kChromaExpand{ 1.3f };
		constexpr float kChromaExpandFact{ 0.69f };
		constexpr float kChromaExpandThr{ 0.5f };

		constexpr float kSmoothCusps{ 0.12f };
		constexpr float kSmoothM{ 0.27f };
		constexpr float kCuspMidBlend{ 1.3f };
		constexpr float kFocusGainBlend{ 0.3f };
		constexpr float kFocusDistance{ 1.35f };
		constexpr float kFocusDistanceScaling{ 1.75f };
		constexpr float kCompressionThreshold{ 0.75f };

		constexpr float kGammaMinimum{ 0.0f };
		constexpr float kGammaMaximum{ 5.0f };
		constexpr float kGammaSearchStep{ 0.4f };
		constexpr float kGammaAccuracy{ 1e-5f };
		constexpr uint32_t kCuspCornerCount{ 6 };
		constexpr uint32_t kTotalCornerCount{ kCuspCornerCount + 2 };
		constexpr float kReachCuspTolerance{ 1e-3f };
		constexpr float kDisplayCuspTolerance{ 1e-7f };

		constexpr Primaries kCam16Primaries{ { 0.8336f, 0.1735f }, { 2.3854f, -1.4659f }, { 0.087f, -0.125f }, { 0.333f, 0.333f } };
		constexpr Primaries kAp0Primaries{ { 0.7347f, 0.2653f }, { 0.0f, 1.0f }, { 0.0001f, -0.077f }, { 0.32168f, 0.33767f } };
		constexpr Primaries kAp1Primaries{ { 0.713f, 0.293f }, { 0.165f, 0.830f }, { 0.128f, 0.044f }, { 0.32168f, 0.33767f } };
		constexpr Primaries kRec709Primaries{ { 0.64f, 0.33f }, { 0.30f, 0.60f }, { 0.15f, 0.06f }, { 0.3127f, 0.3290f } };

		// sRGB/Rec.709(D65) → ACES2065-1(AP0, D60)。Bradford CAT 込みの標準行列。
		constexpr m33 kRec709ToAp0{
			0.4397010f, 0.3829780f, 0.1773350f,
			0.0897923f, 0.8134230f, 0.0967616f,
			0.0175440f, 0.1115440f, 0.8707040f };

		// ---- 行列ヘルパ(行優先。MulMV = M·v)。 ----
		f3 MulMV(const m33& m, const f3& v)
		{
			return { m[0] * v[0] + m[1] * v[1] + m[2] * v[2],
				m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
				m[6] * v[0] + m[7] * v[1] + m[8] * v[2] };
		}
		m33 MulMM(const m33& a, const m33& b)
		{
			m33 r{};
			for (int i = 0; i < 3; ++i)
				for (int j = 0; j < 3; ++j)
					r[i * 3 + j] = a[i * 3 + 0] * b[0 * 3 + j] + a[i * 3 + 1] * b[1 * 3 + j] + a[i * 3 + 2] * b[2 * 3 + j];
			return r;
		}
		m33 Diag(const f3& s) { return { s[0], 0, 0, 0, s[1], 0, 0, 0, s[2] }; }
		m33 Invert(const m33& m)
		{
			const double a{ m[0] }, b{ m[1] }, c{ m[2] }, d{ m[3] }, e{ m[4] }, f{ m[5] }, g{ m[6] }, h{ m[7] }, i{ m[8] };
			const double A{ e * i - f * h }, B{ -(d * i - f * g) }, C{ d * h - e * g };
			const double det{ a * A + b * B + c * C };
			ZEN_ASSERT(std::abs(det) > 1e-30);
			const double inv{ 1.0 / det };
			return { static_cast<float>(A * inv), static_cast<float>(-(b * i - c * h) * inv), static_cast<float>((b * f - c * e) * inv),
				static_cast<float>(B * inv), static_cast<float>((a * i - c * g) * inv), static_cast<float>(-(a * f - c * d) * inv),
				static_cast<float>(C * inv), static_cast<float>(-(a * h - b * g) * inv), static_cast<float>((a * e - b * d) * inv) };
		}
		float Lerp(float a, float b, float t) { return a + (b - a) * t; }
		f3 Lerp3(const f3& a, const f3& b, float t) { return { Lerp(a[0], b[0], t), Lerp(a[1], b[1], t), Lerp(a[2], b[2], t) }; }
		f3 Scale3(float s, const f3& v) { return { s * v[0], s * v[1], s * v[2] }; }

		// 色度座標 → RGB→XYZ(白点の Y=1。適応なし)。
		m33 RgbToXyz(const Primaries& p)
		{
			const m33 chroma{ p.red.x, p.green.x, p.blue.x,
				p.red.y, p.green.y, p.blue.y,
				1.0f - p.red.x - p.red.y, 1.0f - p.green.x - p.green.y, 1.0f - p.blue.x - p.blue.y };
			const f3 white{ p.white.x / p.white.y, 1.0f, (1.0f - p.white.x - p.white.y) / p.white.y };
			const f3 s{ MulMV(Invert(chroma), white) };
			return MulMM(chroma, Diag(s));
		}
		m33 XyzToRgb(const Primaries& p) { return Invert(RgbToXyz(p)); }
		m33 RgbToRgb(const Primaries& src, const Primaries& dst) { return MulMM(XyzToRgb(dst), RgbToXyz(src)); }

		// ---- CAM(Hellwig2022 の派生。定数は移植元どおり)。 ----
		struct JMhParams
		{
			m33 rgbToCam16c{};
			m33 cam16cToRgb{};
			m33 coneToAab{};
			m33 aabToCone{};
			float F_L_n{};
			float cz{};
			float inv_cz{};
			float A_w_J{};
			float inv_A_w_J{};
		};

		float CompressFwdAbs(float Rc)
		{
			const float F_L_Y{ std::pow(Rc, 0.42f) };
			return F_L_Y / (kCamNlOffset + F_L_Y);
		}
		float CompressInvAbs(float Ra)
		{
			const float Ra_lim{ (std::min)(Ra, 0.99f) };
			const float F_L_Y{ (kCamNlOffset * Ra_lim) / (1.0f - Ra_lim) };
			return std::pow(F_L_Y, 1.0f / 0.42f);
		}
		float CompressFwd(float v) { return std::copysign(CompressFwdAbs(std::abs(v)), v); }
		float CompressInv(float v) { return std::copysign(CompressInvAbs(std::abs(v)), v); }

		float AchromaticToJ(float A, float cz) { return kJScale * std::pow(A, cz); }
		float JToAchromatic(float J, float inv_cz) { return std::pow(J * (1.0f / kJScale), inv_cz); }

		float AToY(float A, const JMhParams& p) { return CompressInvAbs(p.A_w_J * A) / p.F_L_n; }
		float YToJAbs(float absY, const JMhParams& p)
		{
			const float Ra{ CompressFwdAbs(absY * p.F_L_n) };
			return AchromaticToJ(Ra * p.inv_A_w_J, p.cz);
		}
		float YToJ(float Y, const JMhParams& p) { return std::copysign(YToJAbs(std::abs(Y), p), Y); }

		f3 RgbToAab(const f3& rgb, const JMhParams& p)
		{
			const f3 rgb_m{ MulMV(p.rgbToCam16c, rgb) };
			const f3 rgb_a{ CompressFwd(rgb_m[0]), CompressFwd(rgb_m[1]), CompressFwd(rgb_m[2]) };
			return MulMV(p.coneToAab, rgb_a);
		}
		f3 AabToJMh(const f3& Aab, const JMhParams& p)
		{
			if (Aab[0] <= 0.0f) { return { 0.0f, 0.0f, 0.0f }; }
			const float J{ AchromaticToJ(Aab[0], p.cz) };
			const float M{ std::sqrt(Aab[1] * Aab[1] + Aab[2] * Aab[2]) };
			const float h_rad{ std::atan2(Aab[2], Aab[1]) };
			float h{ Math::RadiansToDegrees(h_rad) };
			if (h < 0.0f) { h += kHueLimit; }
			// 表の索引に使うので [0, 360) を保証する(-tiny + 360 が 360.0f に丸まるケース・NaN 入力を 0 へ)。
			if (!(h >= 0.0f && h < kHueLimit)) { h = 0.0f; }
			return { J, M, h };
		}
		f3 RgbToJMh(const f3& rgb, const JMhParams& p) { return AabToJMh(RgbToAab(rgb, p), p); }
		f3 JMhToAab(const f3& JMh, float cos_hr, float sin_hr, const JMhParams& p)
		{
			return { JToAchromatic(JMh[0], p.inv_cz), JMh[1] * cos_hr, JMh[1] * sin_hr };
		}
		f3 JMhToAab(const f3& JMh, const JMhParams& p)
		{
			const float h_rad{ Math::DegreesToRadians(JMh[2]) };
			return JMhToAab(JMh, std::cos(h_rad), std::sin(h_rad), p);
		}
		f3 AabToRgb(const f3& Aab, const JMhParams& p)
		{
			const f3 rgb_a{ MulMV(p.aabToCone, Aab) };
			const f3 rgb_m{ CompressInv(rgb_a[0]), CompressInv(rgb_a[1]), CompressInv(rgb_a[2]) };
			return MulMV(p.cam16cToRgb, rgb_m);
		}
		f3 JMhToRgb(const f3& JMh, const JMhParams& p) { return AabToRgb(JMhToAab(JMh, p), p); }

		float ModelGamma() { return kSurround[1] * (1.48f + std::sqrt(kY_b / kReferenceLuminance)); }

		// prims の RGB(1.0 = 100 nits)→ JMh のパラメータ。preMatrix があれば入力 RGB へ先に掛ける
		// (シーンリニア Rec.709 → AP0 の畳み込み用)。
		JMhParams InitJMhParams(const Primaries& prims, const m33* preMatrix)
		{
			const m33 baseConeToAab{
				2.0f, 1.0f, 1.0f / 20.0f,
				1.0f, -12.0f / 11.0f, 1.0f / 11.0f,
				1.0f / 9.0f, 1.0f / 9.0f, -2.0f / 9.0f };

			const m33 MATRIX_16{ XyzToRgb(kCam16Primaries) };
			const m33 RGB_to_XYZ{ RgbToXyz(prims) };
			const f3 XYZ_w{ MulMV(RGB_to_XYZ, f3{ kReferenceLuminance, kReferenceLuminance, kReferenceLuminance }) };
			const float Y_W{ XYZ_w[1] };
			const f3 RGB_w{ MulMV(MATRIX_16, XYZ_w) };

			constexpr float K{ 1.0f / (5.0f * kL_A + 1.0f) };
			constexpr float K4{ K * K * K * K };
			const float F_L{ 0.2f * K4 * (5.0f * kL_A) + 0.1f * std::pow(1.0f - K4, 2.0f) * std::pow(5.0f * kL_A, 1.0f / 3.0f) };
			const float F_L_n{ F_L / kReferenceLuminance };
			const float cz{ ModelGamma() };

			const f3 D_RGB{ F_L_n * Y_W / RGB_w[0], F_L_n * Y_W / RGB_w[1], F_L_n * Y_W / RGB_w[2] };
			const f3 RGB_WC{ D_RGB[0] * RGB_w[0], D_RGB[1] * RGB_w[1], D_RGB[2] * RGB_w[2] };
			const f3 RGB_AW{ CompressFwd(RGB_WC[0]), CompressFwd(RGB_WC[1]), CompressFwd(RGB_WC[2]) };

			const m33 coneToAab{ MulMM(Diag({ kCamNlScale, kCamNlScale, kCamNlScale }), baseConeToAab) };
			const float A_w{ coneToAab[0] * RGB_AW[0] + coneToAab[1] * RGB_AW[1] + coneToAab[2] * RGB_AW[2] };
			const float A_w_J{ CompressFwdAbs(F_L) };

			m33 rgbToCam16{ MulMM(RgbToRgb(prims, kCam16Primaries), Diag({ kReferenceLuminance, kReferenceLuminance, kReferenceLuminance })) };
			if (preMatrix != nullptr) { rgbToCam16 = MulMM(rgbToCam16, *preMatrix); }
			const m33 rgbToCam16c{ MulMM(Diag(D_RGB), rgbToCam16) };

			JMhParams p{};
			p.rgbToCam16c = rgbToCam16c;
			p.cam16cToRgb = Invert(rgbToCam16c);
			const float ab{ 43.0f * kSurround[2] };
			p.coneToAab = { coneToAab[0] / A_w, coneToAab[1] / A_w, coneToAab[2] / A_w,
				coneToAab[3] * ab, coneToAab[4] * ab, coneToAab[5] * ab,
				coneToAab[6] * ab, coneToAab[7] * ab, coneToAab[8] * ab };
			p.aabToCone = Invert(p.coneToAab);
			p.F_L_n = F_L_n;
			p.cz = cz;
			p.inv_cz = 1.0f / cz;
			p.A_w_J = A_w_J;
			p.inv_A_w_J = 1.0f / A_w_J;
			return p;
		}

		// ---- トーンスケール(Daniele Evo)。 ----
		struct ToneScaleParams
		{
			float n{}, n_r{}, g{}, t_1{}, c_t{}, s_2{}, u_2{}, m_2{}, forward_limit{}, inverse_limit{}, log_peak{};
		};

		ToneScaleParams InitToneScaleParams(float peakLuminance)
		{
			const float n{ peakLuminance };
			const float n_r{ 100.0f };
			const float g{ 1.15f };
			const float c{ 0.18f };
			const float c_d{ 10.013f };
			const float w_g{ 0.14f };
			const float t_1{ 0.04f };
			const float r_hit_min{ 128.0f };
			const float r_hit_max{ 896.0f };

			const float r_hit{ r_hit_min + (r_hit_max - r_hit_min) * (std::log(n / n_r) / std::log(10000.0f / 100.0f)) };
			const float m_0{ n / n_r };
			const float m_1{ 0.5f * (m_0 + std::sqrt(m_0 * (m_0 + 4.0f * t_1))) };
			const float u{ std::pow((r_hit / m_1) / ((r_hit / m_1) + 1.0f), g) };
			const float m{ m_1 / u };
			const float w_i{ std::log(n / 100.0f) / std::log(2.0f) };
			const float c_t{ c_d / n_r * (1.0f + w_i * w_g) };
			const float g_ip{ 0.5f * (c_t + std::sqrt(c_t * (c_t + 4.0f * t_1))) };
			const float g_ipp2{ -(m_1 * std::pow(g_ip / m, 1.0f / g)) / (std::pow(g_ip / m, 1.0f / g) - 1.0f) };
			const float w_2{ c / g_ipp2 };
			const float s_2{ w_2 * m_1 * kReferenceLuminance };
			const float u_2{ std::pow((r_hit / m_1) / ((r_hit / m_1) + w_2), g) };
			const float m_2{ m_1 / u_2 };

			ToneScaleParams t{};
			t.n = n;
			t.n_r = n_r;
			t.g = g;
			t.t_1 = t_1;
			t.c_t = c_t;
			t.s_2 = s_2;
			t.u_2 = u_2;
			t.m_2 = m_2;
			t.forward_limit = 8.0f * r_hit;
			t.inverse_limit = n / (u_2 * n_r);
			t.log_peak = std::log10(n / n_r);
			return t;
		}

		float ToneScaleFwd(float Y_in, const ToneScaleParams& pt)
		{
			const float f{ pt.m_2 * std::pow(Y_in / (Y_in + pt.s_2), pt.g) };
			return (std::max)(0.0f, f * f / (f + pt.t_1)) * pt.n_r;
		}
		float ToneScaleAToJFwd(float A, const JMhParams& p, const ToneScaleParams& pt)
		{
			const float Y_in{ AToY(A, p) };
			const float Y_out{ ToneScaleFwd(Y_in, pt) };
			return std::copysign(YToJAbs(Y_out, p), A);
		}

		// ---- クロマ圧縮。 ----
		struct ChromaCompressParams { float sat{}, sat_thr{}, compr{}, chroma_compress_scale{}; };

		ChromaCompressParams InitChromaCompressParams(float peakLuminance, const ToneScaleParams& ts)
		{
			ChromaCompressParams c{};
			c.compr = kChromaCompress + (kChromaCompress * kChromaCompressFact) * ts.log_peak;
			c.sat = (std::max)(0.2f, kChromaExpand - (kChromaExpand * kChromaExpandFact) * ts.log_peak);
			c.sat_thr = kChromaExpandThr / ts.n;
			c.chroma_compress_scale = std::pow(0.03379f * peakLuminance, 0.30596f) - 0.45135f;
			return c;
		}

		float ChromaCompressNorm(float cos_hr1, float sin_hr1, float scale)
		{
			const float cos_hr2{ 2.0f * cos_hr1 * cos_hr1 - 1.0f };
			const float sin_hr2{ 2.0f * cos_hr1 * sin_hr1 };
			const float cos_hr3{ 4.0f * cos_hr1 * cos_hr1 * cos_hr1 - 3.0f * cos_hr1 };
			const float sin_hr3{ 3.0f * sin_hr1 - 4.0f * sin_hr1 * sin_hr1 * sin_hr1 };
			const float M{ 11.34072f * cos_hr1 + 16.46899f * cos_hr2 + 7.88380f * cos_hr3
				+ 14.66441f * sin_hr1 - 6.37224f * sin_hr2 + 9.19364f * sin_hr3 + 77.12896f };
			return M * scale;
		}

		float ToeFwd(float x, float limit, float k1_in, float k2_in)
		{
			if (x > limit) { return x; }
			const float k2{ (std::max)(k2_in, 0.001f) };
			const float k1{ std::sqrt(k1_in * k1_in + k2 * k2) };
			const float k3{ (limit + k1) / (limit + k2) };
			const float minus_b{ k3 * x - k1 };
			const float minus_ac{ k2 * k3 * x };
			return 0.5f * (minus_b + std::sqrt(minus_b * minus_b + 4.0f * minus_ac));
		}

		struct ResolvedShared { float limit_J_max{}, model_gamma_inv{}, reachMaxM{}; };

		f3 ChromaCompressFwd(const f3& JMh, float J_ts, float Mnorm, const ResolvedShared& pr, const ChromaCompressParams& pc)
		{
			const float J{ JMh[0] };
			const float M{ JMh[1] };
			float M_cp{ M };
			if (M != 0.0f)
			{
				const float nJ{ J_ts / pr.limit_J_max };
				const float snJ{ (std::max)(0.0f, 1.0f - nJ) };
				const float limit{ std::pow(nJ, pr.model_gamma_inv) * pr.reachMaxM / Mnorm };
				M_cp = M * std::pow(J_ts / J, pr.model_gamma_inv);
				M_cp = M_cp / Mnorm;
				M_cp = limit - ToeFwd(limit - M_cp, limit - 0.001f, snJ * pc.sat, std::sqrt(nJ * nJ + pc.sat_thr));
				M_cp = ToeFwd(M_cp, limit, nJ * pc.compr, snJ);
				M_cp = M_cp * Mnorm;
			}
			return { J_ts, M_cp, JMh[2] };
		}

		// ---- 表(色相依存)。 ----
		using Table1D = std::array<float, kHueTableSize>;
		using Table3D = std::array<f3, kHueTableSize>;
		constexpr uint32_t kLowerWrap{ 0 };
		constexpr uint32_t kFirstNominal{ kHueTableFirstNominal };
		constexpr uint32_t kUpperWrap{ kHueTableUpperWrap };
		constexpr uint32_t kLastNominal{ kUpperWrap - 1 };

		bool AnyBelowZero(const f3& rgb) { return rgb[0] < 0.0f || rgb[1] < 0.0f || rgb[2] < 0.0f; }

		Table1D MakeReachMTable(const JMhParams& params, float limit_J_max)
		{
			Table1D t{};
			for (uint32_t i = 0; i < kHueTableNominal; ++i)
			{
				const float hue{ static_cast<float>(i) };
				constexpr float search_range{ 50.0f };
				constexpr float search_maximum{ 1300.0f };
				float low{ 0.0f };
				float high{ low + search_range };
				bool outside{ false };
				while (!outside && high < search_maximum)
				{
					outside = AnyBelowZero(JMhToRgb({ limit_J_max, high, hue }, params));
					if (!outside) { low = high; high += search_range; }
				}
				while (high - low > 1e-2f)
				{
					const float sampleM{ (high + low) / 2.0f };
					outside = AnyBelowZero(JMhToRgb({ limit_J_max, sampleM, hue }, params));
					if (outside) { high = sampleM; } else { low = sampleM; }
				}
				t[i + kFirstNominal] = high;
			}
			t[kLowerWrap] = t[kLastNominal];
			t[kUpperWrap] = t[kFirstNominal];
			t[kUpperWrap + 1] = t[kFirstNominal + 1];
			return t;
		}

		f3 UnitCubeCuspCorner(uint32_t corner)
		{
			// R, Y, G, C, B, M の順(色相が単調に回る)。
			return { static_cast<float>(((corner + 1) % kCuspCornerCount) < 3),
				static_cast<float>(((corner + 5) % kCuspCornerCount) < 3),
				static_cast<float>(((corner + 3) % kCuspCornerCount) < 3) };
		}

		using Corners = std::array<f3, kTotalCornerCount>;

		void BuildLimitingCuspCorners(Corners& rgbCorners, Corners& jmhCorners, const JMhParams& params, float peakLuminance)
		{
			std::array<f3, kCuspCornerCount> tempRgb{}, tempJMh{};
			uint32_t minIndex{ 0 };
			for (uint32_t i = 0; i < kCuspCornerCount; ++i)
			{
				tempRgb[i] = Scale3(peakLuminance / kReferenceLuminance, UnitCubeCuspCorner(i));
				tempJMh[i] = RgbToJMh(tempRgb[i], params);
				if (tempJMh[i][2] < tempJMh[minIndex][2]) { minIndex = i; }
			}
			for (uint32_t i = 0; i < kCuspCornerCount; ++i)
			{
				rgbCorners[i + 1] = tempRgb[(i + minIndex) % kCuspCornerCount];
				jmhCorners[i + 1] = tempJMh[(i + minIndex) % kCuspCornerCount];
			}
			rgbCorners[0] = rgbCorners[kCuspCornerCount];
			rgbCorners[kCuspCornerCount + 1] = rgbCorners[1];
			jmhCorners[0] = jmhCorners[kCuspCornerCount];
			jmhCorners[kCuspCornerCount + 1] = jmhCorners[1];
			jmhCorners[0][2] -= kHueLimit;
			jmhCorners[kCuspCornerCount + 1][2] += kHueLimit;
		}

		void FindReachCorners(Corners& jmhCorners, const JMhParams& params, float limitJ, float maximumSource)
		{
			std::array<f3, kCuspCornerCount> temp{};
			const float limitA{ JToAchromatic(limitJ, params.inv_cz) };
			uint32_t minIndex{ 0 };
			for (uint32_t i = 0; i < kCuspCornerCount; ++i)
			{
				const f3 rgbVector{ UnitCubeCuspCorner(i) };
				float lower{ 0.0f };
				float upper{ maximumSource };
				while ((upper - lower) > kReachCuspTolerance)
				{
					const float test{ (lower + upper) / 2.0f };
					const float A{ RgbToAab(Scale3(test, rgbVector), params)[0] };
					if (A < limitA) { lower = test; } else { upper = test; }
					if (A == limitA) { break; }
				}
				temp[i] = RgbToJMh(Scale3(upper, rgbVector), params);
				if (temp[i][2] < temp[minIndex][2]) { minIndex = i; }
			}
			for (uint32_t i = 0; i < kCuspCornerCount; ++i)
			{
				jmhCorners[i + 1] = temp[(i + minIndex) % kCuspCornerCount];
			}
			jmhCorners[0] = jmhCorners[kCuspCornerCount];
			jmhCorners[kCuspCornerCount + 1] = jmhCorners[1];
			jmhCorners[0][2] -= kHueLimit;
			jmhCorners[kCuspCornerCount + 1][2] += kHueLimit;
		}

		constexpr uint32_t kMaxSortedCorners{ 2 * kCuspCornerCount };

		uint32_t ExtractSortedCubeHues(std::array<float, kMaxSortedCorners>& sorted, const Corners& reach, const Corners& display)
		{
			uint32_t idx{ 0 };
			uint32_t reachIdx{ 1 };
			uint32_t displayIdx{ 1 };
			while (reachIdx < kCuspCornerCount + 1 || displayIdx < kCuspCornerCount + 1)
			{
				const float reachHue{ reach[reachIdx][2] };
				const float displayHue{ display[displayIdx][2] };
				if (reachHue == displayHue)
				{
					sorted[idx] = reachHue;
					++reachIdx;
					++displayIdx;
				}
				else if (reachHue < displayHue)
				{
					sorted[idx] = reachHue;
					++reachIdx;
				}
				else
				{
					sorted[idx] = displayHue;
					++displayIdx;
				}
				++idx;
			}
			return idx;
		}

		void BuildHueSampleInterval(uint32_t samples, float lower, float upper, Table1D& hueTable, uint32_t base)
		{
			const float delta{ (upper - lower) / static_cast<float>(samples) };
			for (uint32_t i = 0; i < samples; ++i)
			{
				hueTable[base + i] = lower + static_cast<float>(i) * delta;
			}
		}

		void BuildHueTable(Table1D& hueTable, const std::array<float, kMaxSortedCorners>& sortedHues, uint32_t uniqueHues)
		{
			const float idealSpacing{ static_cast<float>(kHueTableNominal) / kHueLimit };
			std::array<uint32_t, 2 * kCuspCornerCount + 2> samplesCount{};
			uint32_t lastIdx{ 0xFFFFFFFFu };
			uint32_t minIndex{ sortedHues[0] == 0.0f ? 0u : 1u };
			for (uint32_t hueIdx = 0; hueIdx < uniqueHues; ++hueIdx)
			{
				uint32_t nominalIdx{ (std::min)((std::max)(static_cast<uint32_t>(std::round(sortedHues[hueIdx] * idealSpacing)), minIndex), kHueTableNominal - 1) };
				if (lastIdx == nominalIdx)
				{
					if (hueIdx > 1 && samplesCount[hueIdx - 2] != (samplesCount[hueIdx - 1] - 1))
					{
						samplesCount[hueIdx - 1] = samplesCount[hueIdx - 1] - 1;
					}
					else
					{
						nominalIdx = nominalIdx + 1;
					}
				}
				samplesCount[hueIdx] = (std::min)(nominalIdx, kHueTableNominal - 1u);
				lastIdx = minIndex = nominalIdx;
			}

			uint32_t totalSamples{ 0 };
			uint32_t i{ 0 };
			BuildHueSampleInterval(samplesCount[i], 0.0f, sortedHues[i], hueTable, totalSamples + 1);
			totalSamples += samplesCount[i];
			for (++i; i < uniqueHues; ++i)
			{
				const uint32_t samples{ samplesCount[i] - samplesCount[i - 1] };
				BuildHueSampleInterval(samples, sortedHues[i - 1], sortedHues[i], hueTable, totalSamples + 1);
				totalSamples += samples;
			}
			BuildHueSampleInterval(kHueTableNominal - totalSamples, sortedHues[i - 1], kHueLimit, hueTable, totalSamples + 1);

			hueTable[kLowerWrap] = hueTable[kLastNominal] - kHueLimit;
			hueTable[kUpperWrap] = hueTable[kFirstNominal] + kHueLimit;
			hueTable[kUpperWrap + 1] = hueTable[kFirstNominal + 1] + kHueLimit;
		}

		f2 FindDisplayCuspForHue(float hue, const Corners& rgbCorners, const Corners& jmhCorners, const JMhParams& params, f2& previous)
		{
			uint32_t upperCorner{ 1 };
			for (uint32_t i = upperCorner; i < kTotalCornerCount; ++i)
			{
				if (jmhCorners[i][2] > hue) { upperCorner = i; break; }
			}
			const uint32_t lowerCorner{ upperCorner - 1 };
			if (jmhCorners[lowerCorner][2] == hue)
			{
				return { jmhCorners[lowerCorner][0], jmhCorners[lowerCorner][1] };
			}

			const f3 cuspLower{ rgbCorners[lowerCorner] };
			const f3 cuspUpper{ rgbCorners[upperCorner] };
			float lowerT{ (static_cast<float>(upperCorner) == previous[0]) ? previous[1] : 0.0f };
			float upperT{ 1.0f };
			float sampleT{ 0.0f };
			f3 JMh{};
			while ((upperT - lowerT) > kDisplayCuspTolerance)
			{
				sampleT = (lowerT + upperT) / 2.0f;
				JMh = RgbToJMh(Lerp3(cuspLower, cuspUpper, sampleT), params);
				if (JMh[2] < jmhCorners[lowerCorner][2]) { upperT = sampleT; }
				else if (JMh[2] >= jmhCorners[upperCorner][2]) { lowerT = sampleT; }
				else if (JMh[2] > hue) { upperT = sampleT; }
				else { lowerT = sampleT; }
			}
			sampleT = (lowerT + upperT) / 2.0f;
			JMh = RgbToJMh(Lerp3(cuspLower, cuspUpper, sampleT), params);
			previous[0] = static_cast<float>(upperCorner);
			previous[1] = sampleT;
			return { JMh[0], JMh[1] };
		}

		Table3D BuildCuspTable(const Table1D& hueTable, const Corners& rgbCorners, const Corners& jmhCorners, const JMhParams& params)
		{
			f2 previous{ 0.0f, 0.0f };
			Table3D out{};
			for (uint32_t i = kFirstNominal; i < kUpperWrap; ++i)
			{
				const float hue{ hueTable[i] };
				const f2 JM{ FindDisplayCuspForHue(hue, rgbCorners, jmhCorners, params, previous) };
				out[i] = { JM[0], JM[1] * (1.0f + kSmoothM * kSmoothCusps), hue };
			}
			out[kLowerWrap] = { out[kLastNominal][0], out[kLastNominal][1], hueTable[kLowerWrap] };
			out[kUpperWrap] = { out[kFirstNominal][0], out[kFirstNominal][1], hueTable[kUpperWrap] };
			out[kUpperWrap + 1] = { out[kFirstNominal + 1][0], out[kFirstNominal + 1][1], hueTable[kUpperWrap + 1] };
			return out;
		}

		// ---- ガマット圧縮(境界の近似・圧縮ベクトル)。 ----
		float GetFocusGain(float J, float analyticalThreshold, float limit_J_max, float focus_dist)
		{
			float gain{ limit_J_max * focus_dist };
			if (J > analyticalThreshold)
			{
				float adj{ std::log10((limit_J_max - analyticalThreshold) / (std::max)(0.0001f, limit_J_max - J)) };
				adj = adj * adj + 1.0f;
				gain *= adj;
			}
			return gain;
		}

		float SolveJIntersect(float J, float M, float focusJ, float maxJ, float slope_gain)
		{
			const float M_scaled{ M / slope_gain };
			const float a{ M_scaled / focusJ };
			if (J < focusJ)
			{
				const float b{ 1.0f - M_scaled };
				const float c{ -J };
				const float root{ std::sqrt(b * b - 4.0f * a * c) };
				return -2.0f * c / (b + root);
			}
			const float b{ -(1.0f + M_scaled + maxJ * a) };
			const float c{ maxJ * M_scaled + J };
			const float root{ std::sqrt(b * b - 4.0f * a * c) };
			return -2.0f * c / (b - root);
		}

		float SminScaled(float a, float b, float scaleReference)
		{
			const float s{ kSmoothCusps * scaleReference };
			const float h{ (std::max)(s - std::abs(a - b), 0.0f) / s };
			return (std::min)(a, b) - h * h * h * s * (1.0f / 6.0f);
		}

		float CompressionVectorSlope(float intersectJ, float focusJ, float limitJmax, float slope_gain)
		{
			const float dir{ (intersectJ < focusJ) ? intersectJ : (limitJmax - intersectJ) };
			return dir * (intersectJ - focusJ) / (focusJ * slope_gain);
		}

		float EstimateLineBoundaryIntersectionM(float J_axis_intersect, float slope, float inv_gamma, float J_max, float M_max, float J_ref)
		{
			const float normalisedJ{ J_axis_intersect / J_ref };
			const float shifted{ J_ref * std::pow(normalisedJ, inv_gamma) };
			return shifted * M_max / (J_max - slope * M_max);
		}

		float FindGamutBoundaryIntersection(const f2& JMcusp, float J_max, float gamma_top_inv, float gamma_bottom_inv,
			float J_intersect_source, float slope, float J_intersect_cusp)
		{
			const float M_lower{ EstimateLineBoundaryIntersectionM(J_intersect_source, slope, gamma_bottom_inv, JMcusp[0], JMcusp[1], J_intersect_cusp) };
			const float f_cusp{ J_max - J_intersect_cusp };
			const float f_source{ J_max - J_intersect_source };
			const float f_cuspJ{ J_max - JMcusp[0] };
			const float M_upper{ EstimateLineBoundaryIntersectionM(f_source, -slope, gamma_top_inv, f_cuspJ, JMcusp[1], f_cusp) };
			return SminScaled(M_lower, M_upper, JMcusp[1]);
		}

		float RemapMFwd(float M, float gamutBoundaryM, float reachBoundaryM)
		{
			const float ratio{ gamutBoundaryM / reachBoundaryM };
			const float proportion{ (std::max)(ratio, kCompressionThreshold) };
			const float threshold{ proportion * gamutBoundaryM };
			if (M <= threshold || proportion >= 1.0f) { return M; }
			const float mOff{ M - threshold };
			const float gamutOff{ gamutBoundaryM - threshold };
			const float reachOff{ reachBoundaryM - threshold };
			const float scale{ reachOff / ((reachOff / gamutOff) - 1.0f) };
			const float nd{ mOff / scale };
			return threshold + scale * nd / (1.0f + nd);
		}

		float ComputeFocusJ(float cuspJ, float mid_J, float limit_J_max)
		{
			return Lerp(cuspJ, mid_J, (std::min)(1.0f, kCuspMidBlend - (cuspJ / limit_J_max)));
		}

		struct HueDependantGamutParams
		{
			float gamma_bottom_inv{};
			f2 JMcusp{};
			float gamma_top_inv{};
			float focusJ{};
			float analytical_threshold{};
		};

		f3 CompressGamutFwd(const f3& JMh, const ResolvedShared& sr, float focus_dist, const HueDependantGamutParams& hdp)
		{
			const float J{ JMh[0] };
			const float M{ JMh[1] };
			const float slope_gain{ GetFocusGain(J, hdp.analytical_threshold, sr.limit_J_max, focus_dist) };
			const float J_intersect_source{ SolveJIntersect(J, M, hdp.focusJ, sr.limit_J_max, slope_gain) };
			const float gamut_slope{ CompressionVectorSlope(J_intersect_source, hdp.focusJ, sr.limit_J_max, slope_gain) };
			const float J_intersect_cusp{ SolveJIntersect(hdp.JMcusp[0], hdp.JMcusp[1], hdp.focusJ, sr.limit_J_max, slope_gain) };
			const float gamut_boundary_M{ FindGamutBoundaryIntersection(hdp.JMcusp, sr.limit_J_max, hdp.gamma_top_inv, hdp.gamma_bottom_inv,
				J_intersect_source, gamut_slope, J_intersect_cusp) };
			if (gamut_boundary_M <= 0.0f) { return { J, 0.0f, JMh[2] }; }
			const float reachBoundaryM{ EstimateLineBoundaryIntersectionM(J_intersect_source, gamut_slope, sr.model_gamma_inv,
				sr.limit_J_max, sr.reachMaxM, sr.limit_J_max) };
			const float remappedM{ RemapMFwd(M, gamut_boundary_M, reachBoundaryM) };
			return { J_intersect_source + remappedM * gamut_slope, remappedM, JMh[2] };
		}

		// ---- 上側凸包ガンマ(色相ごとの探索)。 ----
		constexpr uint32_t kGammaTestCount{ 5 };
		struct GammaTestData { f3 testJMh; float J_intersect_source; float slope; float J_intersect_cusp; };

		std::array<GammaTestData, kGammaTestCount> GenerateGammaTestData(const f2& JMcusp, float hue, float limit_J_max, float mid_J, float focus_dist)
		{
			constexpr std::array<float, kGammaTestCount> testPositions{ 0.01f, 0.1f, 0.5f, 0.8f, 0.99f };
			std::array<GammaTestData, kGammaTestCount> data{};
			const float analyticalThreshold{ Lerp(JMcusp[0], limit_J_max, kFocusGainBlend) };
			const float focusJ{ ComputeFocusJ(JMcusp[0], mid_J, limit_J_max) };
			for (uint32_t i = 0; i < kGammaTestCount; ++i)
			{
				const float testJ{ Lerp(JMcusp[0], limit_J_max, testPositions[i]) };
				const float slope_gain{ GetFocusGain(testJ, analyticalThreshold, limit_J_max, focus_dist) };
				const float J_intersect_source{ SolveJIntersect(testJ, JMcusp[1], focusJ, limit_J_max, slope_gain) };
				data[i] = { { testJ, JMcusp[1], hue }, J_intersect_source,
					CompressionVectorSlope(J_intersect_source, focusJ, limit_J_max, slope_gain),
					SolveJIntersect(JMcusp[0], JMcusp[1], focusJ, limit_J_max, slope_gain) };
			}
			return data;
		}

		bool OutsideHull(const f3& rgb, float maxRgb) { return rgb[0] > maxRgb || rgb[1] > maxRgb || rgb[2] > maxRgb; }

		bool EvaluateGammaFit(const f2& JMcusp, const std::array<GammaTestData, kGammaTestCount>& data, float topGammaInv,
			float peakLuminance, float limit_J_max, float lowerHullGammaInv, const JMhParams& limitParams)
		{
			const float luminanceLimit{ peakLuminance / kReferenceLuminance };
			for (const GammaTestData& t : data)
			{
				const float approxM{ FindGamutBoundaryIntersection(JMcusp, limit_J_max, topGammaInv, lowerHullGammaInv, t.J_intersect_source, t.slope, t.J_intersect_cusp) };
				const float approxJ{ t.J_intersect_source + t.slope * approxM };
				const f3 rgb{ JMhToRgb({ approxJ, approxM, t.testJMh[2] }, limitParams) };
				if (!OutsideHull(rgb, luminanceLimit)) { return false; }
			}
			return true;
		}

		void MakeUpperHullGamma(const Table1D& hueTable, Table3D& cuspTable, float peakLuminance, float limit_J_max, float mid_J,
			float focus_dist, float lowerHullGammaInv, const JMhParams& limitParams)
		{
			for (uint32_t i = kFirstNominal; i < kUpperWrap; ++i)
			{
				const float hue{ hueTable[i] };
				const f2 JMcusp{ cuspTable[i][0], cuspTable[i][1] };
				const auto data{ GenerateGammaTestData(JMcusp, hue, limit_J_max, mid_J, focus_dist) };
				const auto fits{ [&](float gamma) { return EvaluateGammaFit(JMcusp, data, 1.0f / gamma, peakLuminance, limit_J_max, lowerHullGammaInv, limitParams); } };

				float low{ kGammaMinimum };
				float high{ low + kGammaSearchStep };
				bool outside{ false };
				while (!outside && high < kGammaMaximum)
				{
					if (!fits(high)) { low = high; high += kGammaSearchStep; }
					else { outside = true; }
				}
				while ((high - low) > kGammaAccuracy)
				{
					const float test{ (high + low) / 2.0f };
					if (fits(test)) { high = test; } else { low = test; }
				}
				cuspTable[i][2] = 1.0f / high;
			}
			cuspTable[kLowerWrap][2] = cuspTable[kLastNominal][2];
			cuspTable[kUpperWrap][2] = cuspTable[kFirstNominal][2];
			cuspTable[kUpperWrap + 1][2] = cuspTable[kFirstNominal + 1][2];
		}

		std::array<int32_t, 2> DetermineHueLinearitySearchRange(const Table3D& cuspTable)
		{
			constexpr int32_t lowerPadding{ 0 };
			constexpr int32_t upperPadding{ 1 };
			std::array<int32_t, 2> range{ lowerPadding, upperPadding };
			for (uint32_t i = kFirstNominal; i < kUpperWrap; ++i)
			{
				const uint32_t pos{ kFirstNominal + static_cast<uint32_t>(cuspTable[i][2]) }; // 表の色相の均等格子位置
				const int32_t delta{ static_cast<int32_t>(i) - static_cast<int32_t>(pos) };
				range[0] = (std::min)(range[0], delta + lowerPadding);
				range[1] = (std::max)(range[1], delta + upperPadding);
			}
			return range;
		}

		// ---- 実行時の色相ルックアップ(GPU 版と同じ手順)。 ----
		uint32_t LookupHueInterval(float h, const HueEntry* table, const std::array<int32_t, 2>& range)
		{
			uint32_t i{ kFirstNominal + static_cast<uint32_t>(h) };
			uint32_t i_lo{ static_cast<uint32_t>((std::max)(static_cast<int32_t>(kLowerWrap), static_cast<int32_t>(i) + range[0])) };
			uint32_t i_hi{ static_cast<uint32_t>((std::min)(static_cast<int32_t>(kUpperWrap), static_cast<int32_t>(i) + range[1])) };
			while (i_lo + 1 < i_hi)
			{
				if (h > table[i].hue) { i_lo = i; } else { i_hi = i; }
				i = (i_lo + i_hi) / 2;
			}
			return (std::max)(1u, i_hi);
		}

		void CopyM33(float (&dst)[3][4], const m33& m)
		{
			for (int r = 0; r < 3; ++r)
			{
				dst[r][0] = m[r * 3 + 0];
				dst[r][1] = m[r * 3 + 1];
				dst[r][2] = m[r * 3 + 2];
				dst[r][3] = 0.0f;
			}
		}
		m33 LoadM33(const float (&src)[3][4])
		{
			return { src[0][0], src[0][1], src[0][2], src[1][0], src[1][1], src[1][2], src[2][0], src[2][1], src[2][2] };
		}
	}

	void BuildParams(Params& out, const float peakLuminance)
	{
		// 入力 = ACES2065-1(AP0)。シーンリニア Rec.709 → AP0 を入力行列へ畳み込む(GPU も CPU も 1 行列)。
		const JMhParams pIn{ InitJMhParams(kAp0Primaries, &kRec709ToAp0) };
		const JMhParams pOut{ InitJMhParams(kRec709Primaries, nullptr) };
		const JMhParams pReach{ InitJMhParams(kAp1Primaries, nullptr) };
		const ToneScaleParams ts{ InitToneScaleParams(peakLuminance) };
		const ChromaCompressParams cc{ InitChromaCompressParams(peakLuminance, ts) };

		const float limit_J_max{ YToJ(peakLuminance, pIn) };
		const float model_gamma_inv{ 1.0f / ModelGamma() };
		const Table1D reachM{ MakeReachMTable(pReach, limit_J_max) };

		const float mid_J{ YToJ(ts.c_t * kReferenceLuminance, pIn) };
		const float focus_dist{ kFocusDistance + kFocusDistance * kFocusDistanceScaling * ts.log_peak };
		const float lowerHullGammaInv{ 1.0f / (1.14f + 0.07f * ts.log_peak) };

		// 色相表 + 表示カスプ表(隅の色相を必ず含む不等間隔サンプル)。
		Corners reachCorners{}, limitRgbCorners{}, limitJMhCorners{};
		std::array<float, kMaxSortedCorners> sortedHues{};
		FindReachCorners(reachCorners, pReach, limit_J_max, ts.forward_limit);
		BuildLimitingCuspCorners(limitRgbCorners, limitJMhCorners, pOut, peakLuminance);
		const uint32_t uniqueHues{ ExtractSortedCubeHues(sortedHues, reachCorners, limitJMhCorners) };
		Table1D hueTable{};
		BuildHueTable(hueTable, sortedHues, uniqueHues);
		Table3D cuspTable{ BuildCuspTable(hueTable, limitRgbCorners, limitJMhCorners, pOut) };
		const std::array<int32_t, 2> searchRange{ DetermineHueLinearitySearchRange(cuspTable) };
		MakeUpperHullGamma(hueTable, cuspTable, peakLuminance, limit_J_max, mid_J, focus_dist, lowerHullGammaInv, pOut);

		// ---- GPU ミラーへ詰める。 ----
		out = Params{};
		GpuParams& g{ out.gpu };
		CopyM33(g.inRgbToCam16, pIn.rgbToCam16c);
		CopyM33(g.inConeToAab, pIn.coneToAab);
		CopyM33(g.outAabToCone, pOut.aabToCone);
		CopyM33(g.outCam16ToRgb, pOut.cam16cToRgb);
		g.cam[0] = pIn.F_L_n; g.cam[1] = pIn.cz; g.cam[2] = pIn.inv_cz; g.cam[3] = pIn.A_w_J;
		g.tone[0] = ts.g; g.tone[1] = ts.t_1; g.tone[2] = ts.s_2; g.tone[3] = ts.m_2;
		g.shared[0] = limit_J_max; g.shared[1] = model_gamma_inv; g.shared[2] = pIn.inv_A_w_J; g.shared[3] = ts.n_r;
		g.chroma[0] = cc.sat; g.chroma[1] = cc.sat_thr; g.chroma[2] = cc.compr; g.chroma[3] = cc.chroma_compress_scale;
		g.gamut[0] = mid_J; g.gamut[1] = focus_dist; g.gamut[2] = lowerHullGammaInv; g.gamut[3] = 0.0f;
		g.hueSearch[0] = searchRange[0]; g.hueSearch[1] = searchRange[1];
		for (uint32_t i = 0; i < kHueTableSize; ++i)
		{
			HueEntry& e{ out.table[i] };
			e.hue = hueTable[i];
			e.cuspJ = cuspTable[i][0];
			e.cuspM = cuspTable[i][1];
			e.gammaTopInv = cuspTable[i][2];
			e.reachM = reachM[i];
		}
	}

	Vector3f Apply(const Params& params, const Vector3f& sceneLinearRec709)
	{
		// GPU 版(AcesTonemap.slang)と 1:1 の手順。JMhParams は GPU ミラーから復元(共通の真実 = ブロブ)。
		const GpuParams& g{ params.gpu };
		JMhParams pIn{};
		pIn.rgbToCam16c = LoadM33(g.inRgbToCam16);
		pIn.coneToAab = LoadM33(g.inConeToAab);
		pIn.F_L_n = g.cam[0]; pIn.cz = g.cam[1]; pIn.inv_cz = g.cam[2]; pIn.A_w_J = g.cam[3]; pIn.inv_A_w_J = g.shared[2];
		JMhParams pOut{ pIn };
		pOut.aabToCone = LoadM33(g.outAabToCone);
		pOut.cam16cToRgb = LoadM33(g.outCam16ToRgb);
		ToneScaleParams ts{};
		ts.g = g.tone[0]; ts.t_1 = g.tone[1]; ts.s_2 = g.tone[2]; ts.m_2 = g.tone[3]; ts.n_r = g.shared[3];
		ChromaCompressParams cc{};
		cc.sat = g.chroma[0]; cc.sat_thr = g.chroma[1]; cc.compr = g.chroma[2]; cc.chroma_compress_scale = g.chroma[3];
		const float mid_J{ g.gamut[0] };
		const float focus_dist{ g.gamut[1] };
		const float lowerHullGammaInv{ g.gamut[2] };
		const std::array<int32_t, 2> searchRange{ g.hueSearch[0], g.hueSearch[1] };

		const f3 rgbIn{ sceneLinearRec709.GetX(), sceneLinearRec709.GetY(), sceneLinearRec709.GetZ() };
		const f3 Aab{ RgbToAab(rgbIn, pIn) };
		const f3 JMh{ AabToJMh(Aab, pIn) };

		ResolvedShared rs{};
		rs.limit_J_max = g.shared[0];
		rs.model_gamma_inv = g.shared[1];
		{
			// reachM は均等 1° グリッド(HueEntry::reachM)。
			const uint32_t base{ static_cast<uint32_t>(JMh[2]) };
			const float t{ JMh[2] - static_cast<float>(base) };
			rs.reachMaxM = Lerp(params.table[base + kFirstNominal].reachM, params.table[base + kFirstNominal + 1].reachM, t);
		}
		const float h_rad{ Math::DegreesToRadians(JMh[2]) };
		const float cos_hr{ std::cos(h_rad) };
		const float sin_hr{ std::sin(h_rad) };
		const float Mnorm{ ChromaCompressNorm(cos_hr, sin_hr, cc.chroma_compress_scale) };

		const float J_ts{ ToneScaleAToJFwd(Aab[0], pIn, ts) };
		const f3 tonemapped{ ChromaCompressFwd(JMh, J_ts, Mnorm, rs, cc) };

		f3 compressed{ tonemapped };
		if (tonemapped[0] <= 0.0f)
		{
			compressed = { 0.0f, 0.0f, tonemapped[2] };
		}
		else if (tonemapped[1] <= 0.0f || tonemapped[0] > rs.limit_J_max)
		{
			compressed = { tonemapped[0], 0.0f, tonemapped[2] };
		}
		else
		{
			const uint32_t i_hi{ LookupHueInterval(tonemapped[2], params.table, searchRange) };
			const HueEntry& lo{ params.table[i_hi - 1] };
			const HueEntry& hi{ params.table[i_hi] };
			const float t{ (tonemapped[2] - lo.hue) / (hi.hue - lo.hue) };
			HueDependantGamutParams hdp{};
			hdp.gamma_bottom_inv = lowerHullGammaInv;
			hdp.JMcusp = { Lerp(lo.cuspJ, hi.cuspJ, t), Lerp(lo.cuspM, hi.cuspM, t) };
			hdp.gamma_top_inv = Lerp(lo.gammaTopInv, hi.gammaTopInv, t);
			hdp.focusJ = ComputeFocusJ(hdp.JMcusp[0], mid_J, rs.limit_J_max);
			hdp.analytical_threshold = Lerp(hdp.JMcusp[0], rs.limit_J_max, kFocusGainBlend);
			compressed = CompressGamutFwd(tonemapped, rs, focus_dist, hdp);
		}

		const f3 AabOut{ JMhToAab(compressed, cos_hr, sin_hr, pOut) };
		const f3 rgbOut{ AabToRgb(AabOut, pOut) };
		return Vector3f{ rgbOut[0], rgbOut[1], rgbOut[2] };
	}
}
