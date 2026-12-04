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
	 * 制御点列から作る評価用のスプラインです
	 *
	 * 曲線上の位置は入力キーで指定します。入力キー 2.5 は、点 2 から点 3 へ向かう区間の途中を表します。
	 * 範囲外の入力キーはクランプされます
	 *
	 * @see Docs/Design/Spline.md
	 */
	class ZNENGINE_API SplineCurve final
	{
	public:
		/** 弧長表を作る時の、1 区間あたりの分割数です */
		static constexpr uint32_t kSamplesPerSegment{ 16 };

		SplineCurve() = default;

		/**
		 * 制御点列から曲線を組み立て直します。それまでの内容は捨てられます
		 *
		 * @param points          制御点の配列。空の場合は空の曲線になります
		 * @param closedLoop      true の場合、最後の点から最初の点へ戻る区間を加えます
		 */
		void Build(Span<const SplinePoint> points, bool closedLoop);

		/** 制御点の数を取得します */
		uint32_t NumPoints() const { return static_cast<uint32_t>(_points.size()); }

		/**
		 * 区間の数を取得します。開いた曲線では点の数より 1 少なく、閉じた曲線では点の数と同じです。
		 * 点が 1 個以下の場合は 0 を返します
		 */
		uint32_t NumSegments() const;

		/** 閉じた曲線かどうかを返します */
		bool IsClosedLoop() const { return _closedLoop; }

		/** 入力キーの上限を取得します。区間の数と同じ値です */
		float GetMaxInputKey() const { return static_cast<float>(NumSegments()); }

		/**
		 * 指定された点の値を取得します。接線は Build が確定させた後の値です
		 *
		 * @pre index < NumPoints()
		 */
		const Vector3f& GetPositionAtPoint(uint32_t index) const { return _points[index].position; }
		const Vector3f& GetArriveTangentAtPoint(uint32_t index) const { return _points[index].arriveTangent; }
		const Vector3f& GetLeaveTangentAtPoint(uint32_t index) const { return _points[index].leaveTangent; }
		SplinePointType GetTypeAtPoint(uint32_t index) const { return _points[index].type; }

		/** 入力キーの位置の座標を取得します。点が無い場合は原点を返します */
		Vector3f GetPositionAtKey(float key) const;

		/**
		 * 入力キーの位置の接線を取得します。入力キーに対する位置の微分で、長さはその位置での速さを表します。
		 * 点が 1 個以下の場合と、Constant の区間ではゼロを返します
		 */
		Vector3f GetTangentAtKey(float key) const;

		/** 曲線の全長を取得します */
		float GetLength() const { return _cumulative.empty() ? 0.0f : _cumulative.back(); }

		/** 始点から指定された点までの弧長を取得します。index が点の数以上の場合は全長を返します */
		float GetDistanceAtPoint(uint32_t index) const;

		/** 始点から入力キーの位置までの弧長を取得します */
		float GetDistanceAtKey(float key) const;

		/** 始点からの弧長を受け取り、その位置を表す入力キーを返します。弧長は 0 から全長の範囲にクランプされます */
		float GetKeyAtDistance(float distance) const;

		/** 曲線上で指定された点に最も近い位置の入力キーを取得します。点が 1 個以下の場合は 0 を返します */
		float FindNearestKey(const Vector3f& point) const;

	private:
		struct SegmentRef final
		{
			uint32_t index{ 0 }; // 区間の番号。点 index から次の点へ向かう区間を指す
			float t{ 0.0f };     // 区間の中の位置。0 から 1 の値
		};

		SegmentRef Locate(float key) const;
		uint32_t NextIndex(uint32_t index) const;
		Vector3f SegmentPosition(uint32_t segment, float t) const;
		Vector3f SegmentDerivative(uint32_t segment, float t) const;
		float SegmentArcLength(uint32_t segment, float t0, float t1) const;

		std::vector<SplinePoint> _points{}; // 接線を確定させた写し
		bool _closedLoop{ false };
		// 始点からの弧長の累積表。区間 s の j 番目の分割点までの弧長を _cumulative[s * kSamplesPerSegment + j] に持ち、
		// 末尾に全長を 1 つ加える
		std::vector<float> _cumulative{};
	};
}
