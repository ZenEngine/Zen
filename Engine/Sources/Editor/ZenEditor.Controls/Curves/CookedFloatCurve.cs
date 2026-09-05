using System;
using System.Collections.Generic;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Controls.Curves
{
    /// <summary>
    /// ランタイム向けのフラットなカーブ(不変・SoA)。Id・タンジェントモードは持たず、傾きの数値だけを持つ。
    /// C++ 側の product と同じ並び(tick 昇順・ユニーク)で、評価は <see cref="CurveMath"/> を共有するので
    /// 編集モデルと結果が一致する。二分探索は <see cref="Ticks"/> だけを舐める。
    /// </summary>
    public sealed class CookedFloatCurve
    {
        public CookedFloatCurve(TimeRate rate, long[] ticks, float[] values, float[] inSlopes, float[] outSlopes, CurveInterpolation[] interpolations,
            CurveExtrapolation pre, CurveExtrapolation post)
        {
            int n = ticks.Length;
            if (values.Length != n || inSlopes.Length != n || outSlopes.Length != n || interpolations.Length != n)
            {
                throw new ArgumentException("配列長が一致しない");
            }
            for (int i = 1; i < n; i++)
            {
                if (ticks[i] <= ticks[i - 1]) { throw new ArgumentException("tick は昇順・ユニークでなければならない"); }
            }
            Rate = rate;
            Ticks = ticks;
            Values = values;
            InSlopes = inSlopes;
            OutSlopes = outSlopes;
            Interpolations = interpolations;
            PreExtrapolation = pre;
            PostExtrapolation = post;
        }

        public static CookedFloatCurve FromKeys(TimeRate rate, IReadOnlyList<CurveKey> keys, CurveExtrapolation pre, CurveExtrapolation post)
        {
            int n = keys.Count;
            var ticks = new long[n];
            var values = new float[n];
            var tin = new float[n];
            var tout = new float[n];
            var interp = new CurveInterpolation[n];
            for (int i = 0; i < n; i++)
            {
                CurveKey k = keys[i];
                ticks[i] = k.Tick;
                values[i] = k.Value;
                tin[i] = k.InSlope;
                tout[i] = k.OutSlope;
                interp[i] = k.Interpolation;
            }
            return new CookedFloatCurve(rate, ticks, values, tin, tout, interp, pre, post);
        }

        public TimeRate Rate { get; }
        public long[] Ticks { get; }
        public float[] Values { get; }
        /// <summary>値/秒。</summary>
        public float[] InSlopes { get; }
        public float[] OutSlopes { get; }
        public CurveInterpolation[] Interpolations { get; }
        public CurveExtrapolation PreExtrapolation { get; }
        public CurveExtrapolation PostExtrapolation { get; }

        public int Count => Ticks.Length;

        /// <summary>評価。<paramref name="hint"/> は前回の区間インデックス(単調前進の再生で O(1))。</summary>
        public float Evaluate(double tick, ref int hint)
        {
            int n = Ticks.Length;
            if (n == 0) { return 0; }
            if (n == 1) { return Values[0]; }
            long first = Ticks[0];
            long last = Ticks[n - 1];

            if (tick < first)
            {
                if (PreExtrapolation == CurveExtrapolation.Constant) { return Values[0]; }
                if (PreExtrapolation == CurveExtrapolation.Linear) { return (float)(Values[0] + InSlopes[0] * Rate.TicksToSeconds(tick - first)); }
            }
            else if (tick > last)
            {
                if (PostExtrapolation == CurveExtrapolation.Constant) { return Values[n - 1]; }
                if (PostExtrapolation == CurveExtrapolation.Linear) { return (float)(Values[n - 1] + OutSlopes[n - 1] * Rate.TicksToSeconds(tick - last)); }
            }
            CurveExtrapolation mode = tick < first ? PreExtrapolation : PostExtrapolation;
            double t = CurveMath.WrapTick(mode, tick, first, last, out long cycles);
            float offset = mode == CurveExtrapolation.CycleWithOffset ? cycles * (Values[n - 1] - Values[0]) : 0;

            int i = CurveMath.FindSegment(Ticks, t, hint);
            hint = i;
            if (i < 0) { return Values[0] + offset; }
            if (i >= n - 1) { return Values[n - 1] + offset; }
            double segTicks = Ticks[i + 1] - Ticks[i];
            double u = (t - Ticks[i]) / segTicks;
            return CurveMath.EvaluateSegment(Interpolations[i], Values[i], OutSlopes[i], Values[i + 1], InSlopes[i + 1], Rate.TicksToSeconds(segTicks), u) + offset;
        }

        public float Evaluate(double tick)
        {
            int hint = -1;
            return Evaluate(tick, ref hint);
        }
    }
}
