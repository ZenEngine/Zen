#include "UcsToneMapping.h"
#include <algorithm>
#include <cmath>

namespace zen::ucstonemap
{
	// @thirdparty Begin - gt7_tone_mapping
	// カーブ(GT Tone Mapping のショルダーを収束形にしたもの)・ST 2084 の符号化・ICtCp 変換・混合の手順と既定値は、
	// Polyphony Digital が SIGGRAPH 2025 の Physically Based Shading コースで公開したサンプル実装
	// (gt7_tone_mapping.cpp 1.0, 2025-08-10)を移植した。
	// 変更点: ICtCp のみ(Jzazbz は未移植)、パラメータを GPU へ渡せる平たい構造体にした、負の入力は 0 に寄せる。
	//
	// MIT License
	//
	// Copyright (c) 2025 Polyphony Digital Inc.
	//
	// Permission is hereby granted, free of charge, to any person obtaining a copy
	// of this software and associated documentation files (the "Software"), to deal
	// in the Software without restriction, including without limitation the rights
	// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
	// copies of the Software, and to permit persons to whom the Software is
	// furnished to do so, subject to the following conditions:
	//
	// The above copyright notice and this permission notice shall be included in all
	// copies or substantial portions of the Software.
	//
	// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
	// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
	// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
	// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
	// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
	// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
	// SOFTWARE.
	namespace
	{
		constexpr float kReferenceNits{ 100.0f }; // 1.0 = 100 nits

		// カーブの既定値(SDR 紙白 250 nits を前提に決められた値)。
		constexpr float kAlpha{ 0.25f };
		constexpr float kMidPoint{ 0.538f };
		constexpr float kLinearSection{ 0.444f };
		constexpr float kToeStrength{ 1.280f };
		constexpr float kBlendRatio{ 0.6f };
		constexpr float kFadeStart{ 0.98f };
		constexpr float kFadeEnd{ 1.16f };

		float SmoothStep(const float x, const float edge0, const float edge1)
		{
			const float t{ (x - edge0) / (edge1 - edge0) };
			if (x < edge0) { return 0.0f; }
			if (x > edge1) { return 1.0f; }
			return t * t * (3.0f - 2.0f * t);
		}

		float EvaluateCurve(const Params& p, const float x)
		{
			if (x < 0.0f)
			{
				return 0.0f;
			}
			const float weightLinear{ SmoothStep(x, 0.0f, p.midPoint) };
			const float weightToe{ 1.0f - weightLinear };
			const float shoulder{ p.kA + p.kB * std::exp(x * p.kC) };
			if (x < p.linearSection * p.peak)
			{
				const float toeMapped{ p.midPoint * std::pow(x / p.midPoint, p.toeStrength) };
				return weightToe * toeMapped + weightLinear * x;
			}
			return shoulder;
		}

		// PQ の EOTF(信号 → 1.0 = 100 nits の値)。
		float Pq(float n)
		{
			n = std::clamp(n, 0.0f, 1.0f);
			const float m1{ 0.1593017578125f };
			const float m2{ 78.84375f };
			const float c1{ 0.8359375f };
			const float c2{ 18.8515625f };
			const float c3{ 18.6875f };
			const float np{ std::pow(n, 1.0f / m2) };
			float l{ (std::max)(np - c1, 0.0f) };
			l = l / (c2 - c3 * np);
			l = std::pow(l, 1.0f / m1);
			return l * 10000.0f / kReferenceNits;
		}

		// PQ の逆 EOTF(1.0 = 100 nits の値 → 信号)。元実装どおり 10000 nits 超でも飽和させない。
		float InversePq(const float v)
		{
			const float m1{ 0.1593017578125f };
			const float m2{ 78.84375f };
			const float c1{ 0.8359375f };
			const float c2{ 18.8515625f };
			const float c3{ 18.6875f };
			const float y{ v * kReferenceNits / 10000.0f };
			const float ym{ std::pow(y, m1) };
			return std::exp2(m2 * (std::log2(c1 + c2 * ym) - std::log2(1.0f + c3 * ym)));
		}

		Vector3f ICtCpToRgb(const Vector3f& ictcp)
		{
			const float i{ ictcp.GetX() };
			const float ct{ ictcp.GetY() };
			const float cp{ ictcp.GetZ() };
			const float l{ i + 0.00860904f * ct + 0.11103f * cp };
			const float m{ i - 0.00860904f * ct - 0.11103f * cp };
			const float s{ i + 0.560031f * ct - 0.320627f * cp };
			const float lLin{ Pq(l) };
			const float mLin{ Pq(m) };
			const float sLin{ Pq(s) };
			return Vector3f{
				(std::max)(3.43661f * lLin - 2.50645f * mLin + 0.0698454f * sLin, 0.0f),
				(std::max)(-0.79133f * lLin + 1.9836f * mLin - 0.192271f * sLin, 0.0f),
				(std::max)(-0.0259499f * lLin - 0.0989137f * mLin + 1.12486f * sLin, 0.0f) };
		}

		Params MakeParams(const float targetNits, const float outputScale)
		{
			Params p{};
			p.peak = targetNits / kReferenceNits;
			p.midPoint = kMidPoint;
			p.linearSection = kLinearSection;
			p.toeStrength = kToeStrength;
			const float k{ (kLinearSection - 1.0f) / (kAlpha - 1.0f) };
			p.kA = p.peak * kLinearSection + p.peak * k;
			p.kB = -p.peak * k * std::exp(kLinearSection / k);
			p.kC = -1.0f / (k * p.peak);
			p.blendRatio = kBlendRatio;
			p.fadeStart = kFadeStart;
			p.fadeEnd = kFadeEnd;
			p.peakUcsI = RgbToICtCp(Vector3f{ p.peak, p.peak, p.peak }).GetX();
			p.outputScale = outputScale;
			return p;
		}
	}

	Vector3f RgbToICtCp(const Vector3f& rgb)
	{
		const float r{ rgb.GetX() };
		const float g{ rgb.GetY() };
		const float b{ rgb.GetZ() };
		const float l{ (r * 1688.0f + g * 2146.0f + b * 262.0f) / 4096.0f };
		const float m{ (r * 683.0f + g * 2951.0f + b * 462.0f) / 4096.0f };
		const float s{ (r * 99.0f + g * 309.0f + b * 3688.0f) / 4096.0f };
		const float lPq{ InversePq(l) };
		const float mPq{ InversePq(m) };
		const float sPq{ InversePq(s) };
		return Vector3f{
			(2048.0f * lPq + 2048.0f * mPq) / 4096.0f,
			(6610.0f * lPq - 13613.0f * mPq + 7003.0f * sPq) / 4096.0f,
			(17933.0f * lPq - 17390.0f * mPq - 543.0f * sPq) / 4096.0f };
	}

	Params MakeHdrParams(const float peakNits)
	{
		return MakeParams(std::clamp(peakNits, kMinHdrPeakNits, kMaxHdrPeakNits), 1.0f);
	}

	Params MakeSdrParams()
	{
		return MakeParams(kSdrPaperWhiteNits, kReferenceNits / kSdrPaperWhiteNits);
	}

	Vector3f Apply(const Params& p, const Vector3f& rgb2020)
	{
		const Vector3f rgb{
			(std::max)(rgb2020.GetX(), 0.0f), (std::max)(rgb2020.GetY(), 0.0f), (std::max)(rgb2020.GetZ(), 0.0f) };
		const Vector3f ucs{ RgbToICtCp(rgb) };
		const Vector3f skewed{ EvaluateCurve(p, rgb.GetX()), EvaluateCurve(p, rgb.GetY()), EvaluateCurve(p, rgb.GetZ()) };
		const Vector3f skewedUcs{ RgbToICtCp(skewed) };
		const float chromaScale{ 1.0f - SmoothStep(ucs.GetX() / p.peakUcsI, p.fadeStart, p.fadeEnd) };
		const Vector3f scaled{ ICtCpToRgb(Vector3f{ skewedUcs.GetX(), ucs.GetY() * chromaScale, ucs.GetZ() * chromaScale }) };
		const auto blend = [&p](const float a, const float b)
		{
			return p.outputScale * (std::min)((1.0f - p.blendRatio) * a + p.blendRatio * b, p.peak);
		};
		return Vector3f{
			blend(skewed.GetX(), scaled.GetX()),
			blend(skewed.GetY(), scaled.GetY()),
			blend(skewed.GetZ(), scaled.GetZ()) };
	}
	// @thirdparty End - gt7_tone_mapping
}
