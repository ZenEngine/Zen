#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Spline/SplinePoint.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* 制御点列から組み立てた**評価用のスプライン**(Docs/Design/Spline.md §3)。純粋な計算で、World もコンポーネントも知らない。
	*
	* - パラメータ(入力キー)は点の番号そのもの: key = i + t(区間 i の中の t ∈ [0,1])。開いた曲線は [0, N-1]、
	*   閉じた曲線は [0, N](key = N は点 0 に戻る)。範囲外はクランプする。
	* - 区間 i の形は点 i の種類で決まる: Linear = 直線 / Constant = 点 i に留まる / それ以外 = 3 次 Hermite。
	* - Auto の点の接線は Build が前後の点から決める(Catmull-Rom: (P[i+1] - P[i-1]) / 2。開いた端は隣への差)。
	*   Curve は出の接線を入にも使う(入と出が同じ)。CurveBreak は保存された 2 本をそのまま使う。
	* - 弧長は区間ごとに kSamplesPerSegment 分割した累積表(各小区間は 3 点 Gauss-Legendre)で持つ。距離 → キーは
	*   表の二分探索 + 線形補間。Constant 区間は長さ 0(次の点へ飛ぶ)。
	*/
	class ZNENGINE_API SplineCurve final
	{
	public:
		static constexpr uint32_t kSamplesPerSegment{ 16 };

		SplineCurve() = default;

		/** 点列から組み立て直す(接線の確定 + 弧長表)。点が 0 個なら空の曲線。 */
		void Build(Span<const SplinePoint> points, bool closedLoop);

		[[nodiscard]] uint32_t NumPoints() const noexcept { return static_cast<uint32_t>(_points.size()); }
		/** 区間の数(開いた曲線 = N-1 / 閉じた曲線 = N。点が 1 個以下なら 0)。 */
		[[nodiscard]] uint32_t NumSegments() const noexcept;
		[[nodiscard]] bool IsClosedLoop() const noexcept { return _closedLoop; }
		/** 入力キーの上限(= 区間の数)。 */
		[[nodiscard]] float MaxInputKey() const noexcept { return static_cast<float>(NumSegments()); }

		/** 点 i の位置と、確定後の接線(Auto は計算値・Curve は入 = 出)。 */
		[[nodiscard]] const Vector3f& PointPosition(uint32_t index) const noexcept { return _points[index].position; }
		[[nodiscard]] const Vector3f& ArriveTangent(uint32_t index) const noexcept { return _points[index].arriveTangent; }
		[[nodiscard]] const Vector3f& LeaveTangent(uint32_t index) const noexcept { return _points[index].leaveTangent; }
		[[nodiscard]] SplinePointType PointType(uint32_t index) const noexcept { return _points[index].type; }

		/** キー位置の座標(点が無ければ原点)。 */
		[[nodiscard]] Vector3f Position(float key) const noexcept;
		/** キー位置の接線 dP/dkey(長さ = その場の速さ。点が 1 個以下 / Constant 区間はゼロ)。 */
		[[nodiscard]] Vector3f Tangent(float key) const noexcept;

		/** 曲線の全長。 */
		[[nodiscard]] float Length() const noexcept { return _cumulative.empty() ? 0.0f : _cumulative.back(); }
		/** 始点から点 i までの弧長。 */
		[[nodiscard]] float DistanceAtPoint(uint32_t index) const noexcept;
		/** 始点からキー位置までの弧長。 */
		[[nodiscard]] float DistanceAtKey(float key) const noexcept;
		/** 弧長 → キー(0..Length にクランプ)。 */
		[[nodiscard]] float KeyAtDistance(float distance) const noexcept;

		/** 曲線上で point に最も近いキー(点が無ければ 0)。 */
		[[nodiscard]] float FindNearestKey(const Vector3f& point) const noexcept;

	private:
		struct SegmentRef final
		{
			uint32_t index{ 0 }; // 区間 = 点 index → 次の点
			float t{ 0.0f };     // 区間内パラメータ [0,1]
		};

		[[nodiscard]] SegmentRef Locate(float key) const noexcept;
		[[nodiscard]] uint32_t NextIndex(uint32_t index) const noexcept;
		[[nodiscard]] Vector3f SegmentPosition(uint32_t segment, float t) const noexcept;
		[[nodiscard]] Vector3f SegmentDerivative(uint32_t segment, float t) const noexcept;
		[[nodiscard]] float SegmentArcLength(uint32_t segment, float t0, float t1) const noexcept;

		std::vector<SplinePoint> _points{}; // 接線を確定させた写し
		bool _closedLoop{ false };
		// 弧長表: 区間 s のサンプル j(t = j / kSamplesPerSegment)の累積弧長 = _cumulative[s * kSamplesPerSegment + j]。
		// 末尾に全長を 1 つ足す(要素数 = NumSegments * kSamplesPerSegment + 1)。
		std::vector<float> _cumulative{};
	};
}
