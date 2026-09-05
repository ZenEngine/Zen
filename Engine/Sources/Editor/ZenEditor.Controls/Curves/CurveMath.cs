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
