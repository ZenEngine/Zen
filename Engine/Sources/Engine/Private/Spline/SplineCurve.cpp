#include <ZnEngine/Spline/SplineCurve.h>

#include <algorithm>
#include <cmath>

namespace zen
{
	namespace
	{
		constexpr float kInvSamples{ 1.0f / static_cast<float>(SplineCurve::kSamplesPerSegment) };

		[[nodiscard]] float Clamp01(const float value) noexcept
		{
			return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
		}

		/** 区間の形が Hermite か(Linear / Constant 以外)。 */
		[[nodiscard]] bool IsCurved(const SplinePointType type) noexcept
		{
			return type != SplinePointType::Linear && type != SplinePointType::Constant;
		}
	}

	void SplineCurve::Build(const Span<const SplinePoint> points, const bool closedLoop)
	{
		_points.assign(points.begin(), points.end());
		_closedLoop = closedLoop;
		_cumulative.clear();

		const uint32_t count{ NumPoints() };
		if (count == 0)
		{
			return;
		}

		// 接線の確定。Auto(と接線を持たない Linear / Constant)は前後の点から Catmull-Rom で決める
		// = 手前の曲線区間は Linear の点へも滑らかに入る。Curve は出の接線を入にも使う。
		for (uint32_t i{ 0 }; i < count; ++i)
		{
			SplinePoint& point{ _points[i] };
			if (point.type == SplinePointType::Curve)
			{
				point.arriveTangent = point.leaveTangent;
				continue;
			}
			if (point.type == SplinePointType::CurveBreak)
			{
				continue;
			}
			Vector3f automatic{ 0.0f, 0.0f, 0.0f };
			if (count >= 2)
			{
				const bool hasPrev{ closedLoop || i > 0 };
				const bool hasNext{ closedLoop || i + 1 < count };
				const Vector3f& prev{ points[hasPrev ? (i + count - 1) % count : i].position };
				const Vector3f& next{ points[hasNext ? (i + 1) % count : i].position };
				automatic = (hasPrev && hasNext) ? (next - prev) * 0.5f : (next - prev);
			}
			point.arriveTangent = automatic;
			point.leaveTangent = automatic;
		}

		// 弧長表(区間ごとに kSamplesPerSegment 分割 + 末尾に全長)。
		const uint32_t segments{ NumSegments() };
		_cumulative.resize(static_cast<size_t>(segments) * kSamplesPerSegment + 1);
		float total{ 0.0f };
		size_t cursor{ 0 };
		for (uint32_t s{ 0 }; s < segments; ++s)
		{
			for (uint32_t j{ 0 }; j < kSamplesPerSegment; ++j)
			{
				_cumulative[cursor++] = total;
				total += SegmentArcLength(s, static_cast<float>(j) * kInvSamples, static_cast<float>(j + 1) * kInvSamples);
			}
		}
		_cumulative[cursor] = total;
	}

	uint32_t SplineCurve::NumSegments() const noexcept
	{
		const uint32_t count{ NumPoints() };
		if (count < 2)
		{
			return 0;
		}
		return _closedLoop ? count : count - 1;
	}

	uint32_t SplineCurve::NextIndex(const uint32_t index) const noexcept
	{
		const uint32_t count{ NumPoints() };
		return index + 1 < count ? index + 1 : 0;
	}

	SplineCurve::SegmentRef SplineCurve::Locate(const float key) const noexcept
	{
		const uint32_t segments{ NumSegments() };
		if (segments == 0)
		{
			return SegmentRef{};
		}
		const float maxKey{ static_cast<float>(segments) };
		const float clamped{ key < 0.0f ? 0.0f : (key > maxKey ? maxKey : key) };
		uint32_t index{ static_cast<uint32_t>(std::floor(clamped)) };
		if (index >= segments)
		{
			return SegmentRef{ segments - 1, 1.0f }; // 終端(key = MaxInputKey)は最後の区間の t = 1
		}
		return SegmentRef{ index, Clamp01(clamped - static_cast<float>(index)) };
	}

	Vector3f SplineCurve::SegmentPosition(const uint32_t segment, const float t) const noexcept
	{
		const SplinePoint& p0{ _points[segment] };
		const SplinePoint& p1{ _points[NextIndex(segment)] };
		switch (p0.type)
		{
		case SplinePointType::Linear:
			return Vector3f::Lerp(p0.position, p1.position, t);
		case SplinePointType::Constant:
			return t < 1.0f ? p0.position : p1.position;
		default:
			break;
		}
		const float t2{ t * t };
		const float t3{ t2 * t };
		const float h00{ 2.0f * t3 - 3.0f * t2 + 1.0f };
		const float h10{ t3 - 2.0f * t2 + t };
		const float h01{ -2.0f * t3 + 3.0f * t2 };
		const float h11{ t3 - t2 };
		return p0.position * h00 + p0.leaveTangent * h10 + p1.position * h01 + p1.arriveTangent * h11;
	}

	Vector3f SplineCurve::SegmentDerivative(const uint32_t segment, const float t) const noexcept
	{
		const SplinePoint& p0{ _points[segment] };
		const SplinePoint& p1{ _points[NextIndex(segment)] };
		switch (p0.type)
		{
		case SplinePointType::Linear:
			return p1.position - p0.position;
		case SplinePointType::Constant:
			return Vector3f{ 0.0f, 0.0f, 0.0f };
		default:
			break;
		}
		const float t2{ t * t };
		const float d00{ 6.0f * t2 - 6.0f * t };
		const float d10{ 3.0f * t2 - 4.0f * t + 1.0f };
		const float d01{ -6.0f * t2 + 6.0f * t };
		const float d11{ 3.0f * t2 - 2.0f * t };
		return p0.position * d00 + p0.leaveTangent * d10 + p1.position * d01 + p1.arriveTangent * d11;
	}

	float SplineCurve::SegmentArcLength(const uint32_t segment, const float t0, const float t1) const noexcept
	{
		if (t1 <= t0)
		{
			return 0.0f;
		}
		const SplinePointType type{ _points[segment].type };
		if (type == SplinePointType::Constant)
		{
			return 0.0f;
		}
		if (!IsCurved(type))
		{
			return (_points[NextIndex(segment)].position - _points[segment].position).Length() * (t1 - t0);
		}
		// 3 点 Gauss-Legendre(小区間 1/16 なら 3 次 Hermite の速さに対して十分)。
		constexpr float kNode{ 0.7745966692f }; // sqrt(3/5)
		constexpr float kWeightOuter{ 5.0f / 9.0f };
		constexpr float kWeightCenter{ 8.0f / 9.0f };
		const float half{ (t1 - t0) * 0.5f };
		const float mid{ (t0 + t1) * 0.5f };
		const float speed{
			SegmentDerivative(segment, mid - half * kNode).Length() * kWeightOuter
			+ SegmentDerivative(segment, mid).Length() * kWeightCenter
			+ SegmentDerivative(segment, mid + half * kNode).Length() * kWeightOuter };
		return speed * half;
	}

	Vector3f SplineCurve::Position(const float key) const noexcept
	{
		if (_points.empty())
		{
			return Vector3f{ 0.0f, 0.0f, 0.0f };
		}
		if (NumSegments() == 0)
		{
			return _points.front().position;
		}
		const SegmentRef ref{ Locate(key) };
		return SegmentPosition(ref.index, ref.t);
	}

	Vector3f SplineCurve::Tangent(const float key) const noexcept
	{
		if (NumSegments() == 0)
		{
			return Vector3f{ 0.0f, 0.0f, 0.0f };
		}
		const SegmentRef ref{ Locate(key) };
		return SegmentDerivative(ref.index, ref.t);
	}

	float SplineCurve::DistanceAtPoint(const uint32_t index) const noexcept
	{
		if (_cumulative.empty())
		{
			return 0.0f;
		}
		const size_t sample{ static_cast<size_t>(index) * kSamplesPerSegment };
		return sample < _cumulative.size() ? _cumulative[sample] : _cumulative.back();
	}

	float SplineCurve::DistanceAtKey(const float key) const noexcept
	{
		if (_cumulative.empty())
		{
			return 0.0f;
		}
		const SegmentRef ref{ Locate(key) };
		const float scaled{ ref.t * static_cast<float>(kSamplesPerSegment) };
		uint32_t sample{ static_cast<uint32_t>(std::floor(scaled)) };
		if (sample >= kSamplesPerSegment)
		{
			return _cumulative[static_cast<size_t>(ref.index + 1) * kSamplesPerSegment];
		}
		const float sampleT{ static_cast<float>(sample) * kInvSamples };
		return _cumulative[static_cast<size_t>(ref.index) * kSamplesPerSegment + sample]
			+ SegmentArcLength(ref.index, sampleT, ref.t);
	}

	float SplineCurve::KeyAtDistance(const float distance) const noexcept
	{
		if (_cumulative.size() < 2)
		{
			return 0.0f;
		}
		const float length{ _cumulative.back() };
		const float d{ distance < 0.0f ? 0.0f : (distance > length ? length : distance) };

		// d を超える最初のサンプルの 1 つ前 = d を含む小区間(長さ 0 の Constant 区間は飛ばされる)。
		const auto upper{ std::upper_bound(_cumulative.begin(), _cumulative.end(), d) };
		size_t sample{ static_cast<size_t>(upper - _cumulative.begin()) };
		sample = sample == 0 ? 0 : sample - 1;
		if (sample >= _cumulative.size() - 1)
		{
			return MaxInputKey();
		}
		const uint32_t segment{ static_cast<uint32_t>(sample / kSamplesPerSegment) };
		const uint32_t j{ static_cast<uint32_t>(sample % kSamplesPerSegment) };
		const float begin{ _cumulative[sample] };
		const float span{ _cumulative[sample + 1] - begin };
		const float t0{ static_cast<float>(j) * kInvSamples };
		const float t1{ static_cast<float>(j + 1) * kInvSamples };
		float t{ span > 1.0e-12f ? t0 + (d - begin) / span * kInvSamples : t0 };

		// 小区間内は線形補間の後に Newton で詰める(弧長(t) - 目標 = 0、微分 = 速さ)。
		const float target{ d - begin };
		for (int32_t iteration{ 0 }; iteration < 3; ++iteration)
		{
			const float speed{ SegmentDerivative(segment, t).Length() };
			if (speed < 1.0e-8f)
			{
				break;
			}
			t -= (SegmentArcLength(segment, t0, t) - target) / speed;
			t = t < t0 ? t0 : (t > t1 ? t1 : t);
		}
		return static_cast<float>(segment) + t;
	}

	float SplineCurve::FindNearestKey(const Vector3f& point) const noexcept
	{
		const uint32_t segments{ NumSegments() };
		if (segments == 0)
		{
			return 0.0f;
		}

		// 粗探索: 全区間のサンプル点のうち最も近いもの。
		uint32_t bestSegment{ 0 };
		uint32_t bestSample{ 0 };
		float bestDistanceSq{ -1.0f };
		for (uint32_t s{ 0 }; s < segments; ++s)
		{
			for (uint32_t j{ 0 }; j <= kSamplesPerSegment; ++j)
			{
				const float distanceSq{
					Vector3f::DistanceSquared(SegmentPosition(s, static_cast<float>(j) * kInvSamples), point) };
				if (bestDistanceSq < 0.0f || distanceSq < bestDistanceSq)
				{
					bestDistanceSq = distanceSq;
					bestSegment = s;
					bestSample = j;
				}
			}
		}

		// 精密化: 最寄りサンプルの前後 1 小区間を三分探索する(距離²はこの幅なら単峰とみなせる)。
		const auto refine{ [this, &point](const uint32_t segment, float lo, float hi, float& outT) -> float
		{
			for (int32_t iteration{ 0 }; iteration < 24; ++iteration)
			{
				const float m1{ lo + (hi - lo) / 3.0f };
				const float m2{ hi - (hi - lo) / 3.0f };
				if (Vector3f::DistanceSquared(SegmentPosition(segment, m1), point)
					< Vector3f::DistanceSquared(SegmentPosition(segment, m2), point))
				{
					hi = m2;
				}
				else
				{
					lo = m1;
				}
			}
			outT = (lo + hi) * 0.5f;
			return Vector3f::DistanceSquared(SegmentPosition(segment, outT), point);
		} };

		const float center{ static_cast<float>(bestSample) * kInvSamples };
		float bestT{ 0.0f };
		float best{ refine(bestSegment, Clamp01(center - kInvSamples), Clamp01(center + kInvSamples), bestT) };
		float bestKey{ static_cast<float>(bestSegment) + bestT };

		// サンプルが区間の端なら、隣の区間の側も見る(端の点は 2 区間で共有される)。
		const bool hasNext{ bestSegment + 1 < segments || _closedLoop };
		const bool hasPrev{ bestSegment > 0 || _closedLoop };
		if (bestSample == kSamplesPerSegment && hasNext)
		{
			const uint32_t next{ (bestSegment + 1) % segments };
			float t{ 0.0f };
			if (const float candidate{ refine(next, 0.0f, kInvSamples, t) }; candidate < best)
			{
				best = candidate;
				bestKey = static_cast<float>(next) + t;
			}
		}
		else if (bestSample == 0 && hasPrev)
		{
			const uint32_t prev{ (bestSegment + segments - 1) % segments };
			float t{ 0.0f };
			if (const float candidate{ refine(prev, 1.0f - kInvSamples, 1.0f, t) }; candidate < best)
			{
				best = candidate;
				bestKey = static_cast<float>(prev) + t;
			}
		}
		return bestKey;
	}
}
