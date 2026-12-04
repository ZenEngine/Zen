using System;
using System.Collections.Generic;
using ZenEditor.Mathematics;

namespace ZenEditor.Terrain
{
    /// <summary>制御点の補間の決め方。C++ <c>zen::SplinePointType</c>(SplinePoint.h)と値一致。</summary>
    public enum SplinePointKind : byte
    {
        Auto = 0,
        Curve = 1,
        CurveBreak = 2,
        Linear = 3,
        Constant = 4,
    }

    /// <summary>制御点 1 つ(C++ <c>zen::SplinePoint</c> の写し。座標は所有エンティティのローカル)。</summary>
    public struct SplineControlPoint
    {
        public Vector3 Position;
        public Vector3 ArriveTangent;
        public Vector3 LeaveTangent;
        public SplinePointKind Kind;
    }

    /// <summary>
    /// C++ <c>zen::SplineCurve</c>(Engine/Private/Spline/SplineCurve.cpp)の評価規則の C# 移植(Docs/Design/Spline.md §3)。
    /// 地形スプラインの折れ線化(<see cref="TerrainSplineSync"/>)が、ランタイムの visualizer と同じ形を見るために使う。
    /// <list type="bullet">
    /// <item>key = 点の番号 + 区間内 t。開いた曲線 [0, N−1]・閉じた曲線 [0, N]。範囲外はクランプ。</item>
    /// <item>区間 i の形は点 i の種類: Linear = 直線 / Constant = 点 i に留まる / それ以外 = 3 次 Hermite。</item>
    /// <item>Auto(と Linear / Constant)の接線 = Catmull-Rom((P[i+1] − P[i−1]) / 2。開いた端は隣への差)。
    /// Curve は出の接線を入にも使う。CurveBreak は 2 本そのまま。</item>
    /// <item>弧長 = 区間 16 分割の累積表(小区間は 3 点 Gauss-Legendre)。距離 → キー = 二分探索 + 線形補間 + Newton 3 回。</item>
    /// </list>
    /// </summary>
    public sealed class SplineCurveEval
    {
        public const int SamplesPerSegment = 16;
        private const float InvSamples = 1.0f / SamplesPerSegment;

        private readonly SplineControlPoint[] _points;
        private readonly bool _closed;
        private readonly float[] _cumulative;

        public SplineCurveEval(IReadOnlyList<SplineControlPoint> points, bool closedLoop)
        {
            _points = new SplineControlPoint[points.Count];
            for (int i = 0; i < points.Count; i++)
            {
                _points[i] = points[i];
            }
            _closed = closedLoop;
            int count = _points.Length;
            for (int i = 0; i < count; i++)
            {
                ref SplineControlPoint p = ref _points[i];
                if (p.Kind == SplinePointKind.Curve)
                {
                    p.ArriveTangent = p.LeaveTangent;
                    continue;
                }
                if (p.Kind == SplinePointKind.CurveBreak)
                {
                    continue;
                }
                Vector3 automatic = Vector3.Zero;
                if (count >= 2)
                {
                    bool hasPrev = closedLoop || i > 0;
                    bool hasNext = closedLoop || i + 1 < count;
                    Vector3 prev = points[hasPrev ? (i + count - 1) % count : i].Position;
                    Vector3 next = points[hasNext ? (i + 1) % count : i].Position;
                    automatic = (hasPrev && hasNext) ? (next - prev) * 0.5f : (next - prev);
                }
                p.ArriveTangent = automatic;
                p.LeaveTangent = automatic;
            }
            int segments = NumSegments;
            _cumulative = new float[segments * SamplesPerSegment + 1];
            float total = 0.0f;
            int cursor = 0;
            for (int s = 0; s < segments; s++)
            {
                for (int j = 0; j < SamplesPerSegment; j++)
                {
                    _cumulative[cursor++] = total;
                    total += SegmentArcLength(s, j * InvSamples, (j + 1) * InvSamples);
                }
            }
            _cumulative[cursor] = total;
        }

        public int NumPoints => _points.Length;
        public int NumSegments => _points.Length < 2 ? 0 : (_closed ? _points.Length : _points.Length - 1);
        public float MaxInputKey => NumSegments;
        public float Length => _cumulative.Length == 0 ? 0.0f : _cumulative[^1];
        public bool IsClosedLoop => _closed;

        public Vector3 GetPositionAtKey(float key)
        {
            if (_points.Length == 0)
            {
                return Vector3.Zero;
            }
            if (NumSegments == 0)
            {
                return _points[0].Position;
            }
            (int index, float t) = Locate(key);
            return SegmentPosition(index, t);
        }

        public Vector3 GetTangentAtKey(float key)
        {
            if (NumSegments == 0)
            {
                return Vector3.Zero;
            }
            (int index, float t) = Locate(key);
            return SegmentDerivative(index, t);
        }

        public float GetDistanceAtPoint(int index)
        {
            if (_cumulative.Length == 0)
            {
                return 0.0f;
            }
            int sample = index * SamplesPerSegment;
            return sample < _cumulative.Length ? _cumulative[sample] : _cumulative[^1];
        }

        public float GetKeyAtDistance(float distance)
        {
            if (_cumulative.Length < 2)
            {
                return 0.0f;
            }
            float length = _cumulative[^1];
            float d = Math.Clamp(distance, 0.0f, length);
            int upper = UpperBound(_cumulative, d);
            int sample = upper == 0 ? 0 : upper - 1;
            if (sample >= _cumulative.Length - 1)
            {
                return MaxInputKey;
            }
            int segment = sample / SamplesPerSegment;
            int j = sample % SamplesPerSegment;
            float begin = _cumulative[sample];
            float span = _cumulative[sample + 1] - begin;
            float t0 = j * InvSamples;
            float t1 = (j + 1) * InvSamples;
            float t = span > 1.0e-12f ? t0 + (d - begin) / span * InvSamples : t0;
            for (int iteration = 0; iteration < 3; iteration++)
            {
                float f = begin + SegmentArcLength(segment, t0, t) - d;
                float speed = SegmentDerivative(segment, t).Length();
                if (speed <= 1.0e-6f)
                {
                    break;
                }
                t = Math.Clamp(t - f / speed, t0, t1);
            }
            return segment + t;
        }

        private static int UpperBound(float[] values, float value)
        {
            int lo = 0, hi = values.Length;
            while (lo < hi)
            {
                int mid = (lo + hi) >> 1;
                if (values[mid] <= value)
                {
                    lo = mid + 1;
                }
                else
                {
                    hi = mid;
                }
            }
            return lo;
        }

        private (int Index, float T) Locate(float key)
        {
            int segments = NumSegments;
            if (segments == 0)
            {
                return (0, 0.0f);
            }
            float clamped = Math.Clamp(key, 0.0f, segments);
            int index = (int)MathF.Floor(clamped);
            if (index >= segments)
            {
                return (segments - 1, 1.0f);
            }
            return (index, Math.Clamp(clamped - index, 0.0f, 1.0f));
        }

        private int NextIndex(int index) => index + 1 < _points.Length ? index + 1 : 0;

        private static bool IsCurved(SplinePointKind kind) =>
            kind is SplinePointKind.Auto or SplinePointKind.Curve or SplinePointKind.CurveBreak;

        private Vector3 SegmentPosition(int segment, float t)
        {
            ref readonly SplineControlPoint p0 = ref _points[segment];
            ref readonly SplineControlPoint p1 = ref _points[NextIndex(segment)];
            switch (p0.Kind)
            {
                case SplinePointKind.Linear:
                    return Vector3.Lerp(p0.Position, p1.Position, t);
                case SplinePointKind.Constant:
                    return t < 1.0f ? p0.Position : p1.Position;
            }
            float t2 = t * t;
            float t3 = t2 * t;
            float h00 = 2.0f * t3 - 3.0f * t2 + 1.0f;
            float h10 = t3 - 2.0f * t2 + t;
            float h01 = -2.0f * t3 + 3.0f * t2;
            float h11 = t3 - t2;
            return p0.Position * h00 + p0.LeaveTangent * h10 + p1.Position * h01 + p1.ArriveTangent * h11;
        }

        private Vector3 SegmentDerivative(int segment, float t)
        {
            ref readonly SplineControlPoint p0 = ref _points[segment];
            ref readonly SplineControlPoint p1 = ref _points[NextIndex(segment)];
            switch (p0.Kind)
            {
                case SplinePointKind.Linear:
                    return p1.Position - p0.Position;
                case SplinePointKind.Constant:
                    return Vector3.Zero;
            }
            float t2 = t * t;
            float d00 = 6.0f * t2 - 6.0f * t;
            float d10 = 3.0f * t2 - 4.0f * t + 1.0f;
            float d01 = -6.0f * t2 + 6.0f * t;
            float d11 = 3.0f * t2 - 2.0f * t;
            return p0.Position * d00 + p0.LeaveTangent * d10 + p1.Position * d01 + p1.ArriveTangent * d11;
        }

        private float SegmentArcLength(int segment, float t0, float t1)
        {
            if (t1 <= t0)
            {
                return 0.0f;
            }
            SplinePointKind kind = _points[segment].Kind;
            if (kind == SplinePointKind.Constant)
            {
                return 0.0f;
            }
            if (!IsCurved(kind))
            {
                return (_points[NextIndex(segment)].Position - _points[segment].Position).Length() * (t1 - t0);
            }
            const float node = 0.7745966692f; // sqrt(3/5)
            const float weightOuter = 5.0f / 9.0f;
            const float weightCenter = 8.0f / 9.0f;
            float half = (t1 - t0) * 0.5f;
            float mid = (t0 + t1) * 0.5f;
            float speed = SegmentDerivative(segment, mid - half * node).Length() * weightOuter
                + SegmentDerivative(segment, mid).Length() * weightCenter
                + SegmentDerivative(segment, mid + half * node).Length() * weightOuter;
            return speed * half;
        }

        /// <summary>
        /// 弧長で等間隔(目安 <paramref name="spacing"/> m)に折れ線化する。制御点の位置は必ず含める
        /// (区間ごとに ceil(区間長 / spacing) 分割)。閉じた曲線は始点へ戻る点を末尾に**含めない**(Closed が別に伝わる)。
        /// 点 0 個 = 空、1 個 = その点。
        /// </summary>
        public List<Vector3> Polyline(float spacing)
        {
            var result = new List<Vector3>();
            foreach ((Vector3 position, float _) in PolylineWithKeys(spacing))
            {
                result.Add(position);
            }
            return result;
        }

        /// <summary><see cref="Polyline"/> と同じ点列に、各点の入力キー(点番号 + 区間内 t)を添えたもの(点ごとの幅などの補間用)。</summary>
        public List<(Vector3 Position, float Key)> PolylineWithKeys(float spacing)
        {
            var result = new List<(Vector3, float)>();
            if (_points.Length == 0)
            {
                return result;
            }
            int segments = NumSegments;
            if (segments == 0)
            {
                result.Add((_points[0].Position, 0.0f));
                return result;
            }
            spacing = spacing > 0.01f ? spacing : 0.01f;
            for (int s = 0; s < segments; s++)
            {
                float begin = GetDistanceAtPoint(s);
                float end = s + 1 < segments ? GetDistanceAtPoint(s + 1) : Length;
                float span = end - begin;
                int divisions = Math.Max(1, (int)MathF.Ceiling(span / spacing));
                divisions = Math.Min(divisions, 4096);
                for (int i = 0; i < divisions; i++)
                {
                    float d = begin + span * i / divisions;
                    float key = span <= 1.0e-6f ? s : GetKeyAtDistance(d);
                    // 区間 s の中に留める(累積表の端で隣の区間へ丸まらないように)。
                    key = Math.Clamp(key, s, s + 1);
                    result.Add((SegmentPosition(s, key - s), key));
                }
            }
            if (!_closed)
            {
                result.Add((_points[^1].Position, segments));
            }
            return result;
        }
    }
}
