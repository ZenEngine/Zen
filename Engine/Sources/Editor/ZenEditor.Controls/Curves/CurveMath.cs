using System;
using System.Collections.Generic;

namespace ZenEditor.Controls.Curves
{
    /// <summary>
    /// カーブ評価と自動タンジェントの純関数。編集モデル(<see cref="FloatCurve"/>)と cook 済み表現
    /// (<see cref="CookedFloatCurve"/>)の両方がここを使う = 評価結果が一致する。
    /// </summary>
    public static class CurveMath
    {
        /// <summary>
        /// 1 区間の評価。u ∈ [0,1]、<paramref name="segmentSeconds"/> = 区間長(秒)。
        /// 傾きは 値/秒 なので、正規化パラメータ u に対する接線は 傾き × 区間秒。
        /// </summary>
        public static float EvaluateSegment(
            CurveInterpolation interpolation,
            float v0, float outSlope0,
            float v1, float inSlope1,
            double segmentSeconds, double u)
        {
            switch (interpolation)
            {
                case CurveInterpolation.Constant:
                    return v0;
                case CurveInterpolation.Linear:
                    return (float)(v0 + (v1 - v0) * u);
                default:
                    {
                        double m0 = outSlope0 * segmentSeconds;
                        double m1 = inSlope1 * segmentSeconds;
                        double u2 = u * u;
                        double u3 = u2 * u;
                        double h00 = 2 * u3 - 3 * u2 + 1;
                        double h10 = u3 - 2 * u2 + u;
                        double h01 = -2 * u3 + 3 * u2;
                        double h11 = u3 - u2;
                        return (float)(h00 * v0 + h10 * m0 + h01 * v1 + h11 * m1);
                    }
            }
        }

        /// <summary>重み付きの逆算(時刻 → Bezier パラメータ)の最大反復回数。C++ 評価器と同じ値・同じ手順であること。</summary>
        public const int WeightedSolveIterations = 24;

        /// <summary>
        /// キー a → b の 1 区間を評価する(重み付きの側があれば <see cref="EvaluateWeightedSegment"/>、無ければ
        /// <see cref="EvaluateSegment"/>)。u ∈ [0,1]、<paramref name="segmentSeconds"/> = 区間長(秒)。
        /// </summary>
        public static float EvaluateKeySegment(in CurveKey a, in CurveKey b, double segmentSeconds, double u)
        {
            if (a.Interpolation == CurveInterpolation.Cubic && (a.IsOutWeighted || b.IsInWeighted))
            {
                return EvaluateWeightedSegment(
                    a.Value, a.OutSlope, a.IsOutWeighted ? a.OutWeight : double.NaN,
                    b.Value, b.InSlope, b.IsInWeighted ? b.InWeight : double.NaN,
                    segmentSeconds, u);
            }
            return EvaluateSegment(a.Interpolation, a.Value, a.OutSlope, b.Value, b.InSlope, segmentSeconds, u);
        }

        /// <summary>
        /// 重み付き 3 次区間。区間を (秒, 値) 平面の 3 次 Bezier とみなす: 制御点は
        /// P0=(0,v0)・P1=(a, v0+outSlope0·a)・P2=(T-b, v1-inSlope1·b)・P3=(T,v1)。
        /// a / b = 出側 / 入側ハンドルの水平長(秒)。負値・NaN(重み無しの側)は T/3、それ以外は T で頭打ち
        /// (両方 ≤ T なら時間方向が単調 = 時刻に対して値が一意)。a=b=T/3 のとき 3 次エルミートと同じ曲線になる。
        /// 時刻 → パラメータ s は Newton 法 + 二分法(固定回数・同じ演算順)で解く。
        /// </summary>
        public static float EvaluateWeightedSegment(
            float v0, float outSlope0, double outHandleSeconds,
            float v1, float inSlope1, double inHandleSeconds,
            double segmentSeconds, double u)
        {
            double T = segmentSeconds;
            double a = WeightedHandle(outHandleSeconds, T);
            double b = WeightedHandle(inHandleSeconds, T);
            double s = SolveWeightedParameter(a, b, T, u);

            double y1 = v0 + outSlope0 * a;
            double y2 = v1 - inSlope1 * b;
            double r = 1 - s;
            return (float)(r * r * r * v0 + 3 * r * r * s * y1 + 3 * r * s * s * y2 + s * s * s * v1);
        }

        /// <summary>重み付き区間の実効ハンドル長(秒)。負値・NaN(重み無しの側)は T/3、それ以外は T で頭打ち。</summary>
        private static double WeightedHandle(double handleSeconds, double T) =>
            !(handleSeconds >= 0) ? T / 3 : Math.Min(handleSeconds, T);

        /// <summary>時刻 u·T に対応する Bezier パラメータ s(X(s) = u·T)。C++ 評価器と同じ手順・同じ演算順。</summary>
        private static double SolveWeightedParameter(double a, double b, double T, double u)
        {
            double x = u * T;

            // X(s) = c3 s^3 + c2 s^2 + c1 s(P0.x = 0, P3.x = T)
            double c1 = 3 * a;
            double c2 = 3 * (T - b) - 6 * a;
            double c3 = 3 * a + 3 * b - 2 * T;
            double s = u;
            double lo = 0, hi = 1;
            double tolerance = 1e-9 * T;
            for (int i = 0; i < WeightedSolveIterations; i++)
            {
                double fx = ((c3 * s + c2) * s + c1) * s - x;
                if (Math.Abs(fx) <= tolerance) { break; }
                if (fx > 0) { hi = s; } else { lo = s; }
                double d = (3 * c3 * s + 2 * c2) * s + c1;
                double next = d > 0 ? s - fx / d : -1;
                if (!(next > lo && next < hi)) { next = 0.5 * (lo + hi); }
                s = next;
            }
            return s;
        }

        /// <summary>
        /// 区間を途中で分けたときの新しいキー(<see cref="SplitKeySegment"/>)。<see cref="Weighted"/> なら分けた両側を
        /// 重み付きの Bezier として持つ: 左キーの出側 = <see cref="LeftOutWeight"/>、新キーの入 / 出 = <see cref="InWeight"/> /
        /// <see cref="OutWeight"/>、右キーの入側 = <see cref="RightInWeight"/>(いずれも秒。左右キーの傾きは変わらない)。
        /// </summary>
        public readonly record struct SegmentSplit(
            float Value, float Slope, bool Weighted,
            double LeftOutWeight = 0, double InWeight = 0, double OutWeight = 0, double RightInWeight = 0);

        /// <summary>
        /// キー a → b の区間を u ∈ (0,1) で分けて、曲線の形を変えない新しいキーを求める(形状維持の挿入)。
        /// <list type="bullet">
        ///   <item>Constant / Linear: その時刻の値。傾きは区間の傾き(Constant は 0)。</item>
        ///   <item>重み無しの 3 次(エルミート): 部分区間も同じ端の傾きを持つエルミートなので、新キー = 値と微分(左右キーはそのまま)。</item>
        ///   <item>重み付き: (秒, 値) 平面の 3 次 Bezier を de Casteljau で分け、両側のハンドル長を重みにする。
        ///   評価側の頭打ち(ハンドル ≤ 区間長)に掛からない範囲で同じ曲線になる。</item>
        /// </list>
        /// 左右キーの Auto 系の傾きは、キーが増えると再計算で変わる = 呼び出し側が今の傾きで固定すること。
        /// </summary>
        public static SegmentSplit SplitKeySegment(in CurveKey a, in CurveKey b, double segmentSeconds, double u)
        {
            double T = segmentSeconds;
            switch (a.Interpolation)
            {
                case CurveInterpolation.Constant:
                    return new SegmentSplit(a.Value, 0, false);
                case CurveInterpolation.Linear:
                    return new SegmentSplit(EvaluateKeySegment(a, b, T, u), T > 0 ? (float)((b.Value - a.Value) / T) : 0, false);
            }
            if (!(a.IsOutWeighted || b.IsInWeighted))
            {
                // エルミートの値と dv/du(→ 秒あたりへ)。
                double m0 = a.OutSlope * T;
                double m1 = b.InSlope * T;
                double u2 = u * u;
                double dh00 = 6 * u2 - 6 * u;
                double dh10 = 3 * u2 - 4 * u + 1;
                double dh01 = -6 * u2 + 6 * u;
                double dh11 = 3 * u2 - 2 * u;
                double dvdu = dh00 * a.Value + dh10 * m0 + dh01 * b.Value + dh11 * m1;
                return new SegmentSplit(EvaluateKeySegment(a, b, T, u), T > 0 ? (float)(dvdu / T) : 0, false);
            }

            double ha = WeightedHandle(a.IsOutWeighted ? a.OutWeight : double.NaN, T);
            double hb = WeightedHandle(b.IsInWeighted ? b.InWeight : double.NaN, T);
            double s = SolveWeightedParameter(ha, hb, T, u);
            // 制御点(秒, 値)と de Casteljau。
            (double X, double Y) p0 = (0, a.Value);
            (double X, double Y) p1 = (ha, a.Value + a.OutSlope * ha);
            (double X, double Y) p2 = (T - hb, b.Value - b.InSlope * hb);
            (double X, double Y) p3 = (T, b.Value);
            (double X, double Y) Lerp((double X, double Y) p, (double X, double Y) q) => (p.X + (q.X - p.X) * s, p.Y + (q.Y - p.Y) * s);
            var p01 = Lerp(p0, p1);
            var p12 = Lerp(p1, p2);
            var p23 = Lerp(p2, p3);
            var p012 = Lerp(p01, p12);
            var p123 = Lerp(p12, p23);
            var point = Lerp(p012, p123);
            double dx = p123.X - p012.X;
            float slope = dx > 1e-12
                ? (float)((p123.Y - p012.Y) / dx)
                : (float)(point.X - p01.X > 1e-12 ? (point.Y - p01.Y) / (point.X - p01.X) : 0);
            return new SegmentSplit(
                (float)point.Y, slope, true,
                LeftOutWeight: p01.X,
                InWeight: point.X - p012.X,
                OutWeight: p123.X - point.X,
                RightInWeight: T - p23.X);
        }

        /// <summary>
        /// 範囲外の tick を外挿規則に従ってキー範囲 [first,last] 内へ写す。
        /// 戻り値 = 写した tick。<paramref name="valueOffset"/> = CycleWithOffset の周回分の加算値
        /// (呼び出し側が (last-first) 区間の値差を掛けて足す。周回数を返す)。
        /// Constant/Linear は写さない(呼び出し側が端の値/傾きで処理)。
        /// </summary>
        public static double WrapTick(CurveExtrapolation mode, double tick, long first, long last, out long cycles)
        {
            cycles = 0;
            long len = last - first;
            if (len <= 0 || (tick >= first && tick <= last))
            {
                return tick;
            }
            switch (mode)
            {
                case CurveExtrapolation.Cycle:
                case CurveExtrapolation.CycleWithOffset:
                    {
                        double rel = tick - first;
                        double c = Math.Floor(rel / len);
                        cycles = (long)c;
                        return first + (rel - c * len);
                    }
                case CurveExtrapolation.Oscillate:
                    {
                        double rel = tick - first;
                        double period = 2.0 * len;
                        double m = rel - Math.Floor(rel / period) * period; // [0, 2len)
                        if (m > len) { m = period - m; }
                        return first + m;
                    }
                default:
                    return tick;
            }
        }

        /// <summary>
        /// ソート済みキー列の中で tick を含む区間の先頭インデックス(keys[i].Tick ≤ tick &lt; keys[i+1].Tick)。
        /// tick が最初のキーより前なら -1、最後のキー以降なら Count-1。<paramref name="hint"/> は前回結果(前進探索の起点)。
        /// </summary>
        public static int FindSegment(IReadOnlyList<long> ticks, double tick, int hint = -1)
        {
            int n = ticks.Count;
            if (n == 0 || tick < ticks[0]) { return -1; }
            if (tick >= ticks[n - 1]) { return n - 1; }
            // 前回の近傍を先に試す(再生時は単調前進)。
            if (hint >= 0 && hint < n - 1)
            {
                if (tick >= ticks[hint] && tick < ticks[hint + 1]) { return hint; }
                if (hint + 2 < n && tick >= ticks[hint + 1] && tick < ticks[hint + 2]) { return hint + 1; }
            }
            int lo = 0, hi = n - 1;
            while (hi - lo > 1)
            {
                int mid = (lo + hi) >> 1;
                if (ticks[mid] <= tick) { lo = mid; } else { hi = mid; }
            }
            return lo;
        }

        /// <summary>
        /// 自動タンジェント(単調 3 次: 隣接する割線の符号が違う/どちらかが 0 なら 0、そうでなければ調和平均で
        /// 飛び越えを抑える)。両端は隣への割線。傾きは 値/秒。
        /// </summary>
        public static (float In, float Out) MonotoneTangent(
            double? prevSeconds, float? prevValue,
            double seconds, float value,
            double? nextSeconds, float? nextValue)
        {
            double? sPrev = prevSeconds.HasValue ? Secant(prevSeconds.Value, prevValue!.Value, seconds, value) : null;
            double? sNext = nextSeconds.HasValue ? Secant(seconds, value, nextSeconds.Value, nextValue!.Value) : null;
            double m;
            if (sPrev.HasValue && sNext.HasValue)
            {
                double a = sPrev.Value, b = sNext.Value;
                if (a == 0 || b == 0 || Math.Sign(a) != Math.Sign(b))
                {
                    m = 0;
                }
                else
                {
                    double h0 = seconds - prevSeconds!.Value;
                    double h1 = nextSeconds!.Value - seconds;
                    // Fritsch–Carlson の重み付き調和平均。
                    double w0 = 2 * h1 + h0;
                    double w1 = h1 + 2 * h0;
                    m = (w0 + w1) / (w0 / a + w1 / b);
                }
            }
            else
            {
                m = sPrev ?? sNext ?? 0;
            }
            float f = (float)m;
            return (f, f);
        }

        /// <summary>自動タンジェント(滑らか優先: 前後のキーを結ぶ割線。両端は隣への割線)。</summary>
        public static (float In, float Out) SmoothTangent(
            double? prevSeconds, float? prevValue,
            double seconds, float value,
            double? nextSeconds, float? nextValue)
        {
            double m;
            if (prevSeconds.HasValue && nextSeconds.HasValue)
            {
                m = Secant(prevSeconds.Value, prevValue!.Value, nextSeconds.Value, nextValue!.Value);
            }
            else if (prevSeconds.HasValue)
            {
                m = Secant(prevSeconds.Value, prevValue!.Value, seconds, value);
            }
            else if (nextSeconds.HasValue)
            {
                m = Secant(seconds, value, nextSeconds.Value, nextValue!.Value);
            }
            else
            {
                m = 0;
            }
            float f = (float)m;
            return (f, f);
        }

        private static double Secant(double s0, float v0, double s1, float v1)
        {
            double ds = s1 - s0;
            return ds <= 0 ? 0 : (v1 - v0) / ds;
        }
    }
}
