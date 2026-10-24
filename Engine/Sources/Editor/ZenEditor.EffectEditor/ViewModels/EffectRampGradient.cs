using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Controls;
using ZenEditor.Effect;
using ZenEditor.Mathematics;

namespace ZenEditor.EffectEditor.ViewModels
{
    /// <summary>
    /// ColorRamp(制御点 = 時刻 + RGBA)⇄ グラデーション(色と不透明度が別々のストップ列)。
    /// ランプ → グラデーション: 各制御点を色ストップと不透明度ストップの両方に置く。
    /// グラデーション → ランプ: 両方のストップ位置の和で、色と不透明度をそれぞれ評価した制御点にする(どちらも線形補間なので
    /// 区分線形の形は変わらない)。
    /// </summary>
    public static class EffectRampGradient
    {
        public static ColorGradientData ToGradient(IReadOnlyList<EffectRampStop> stops, Vector4 fallback)
        {
            List<EffectRampStop> sorted = stops.OrderBy(s => s.Time).ToList();
            if (sorted.Count == 0)
            {
                sorted.Add(new EffectRampStop { Time = 0f, Value = fallback });
            }
            return new ColorGradientData(
                GradientInterpolation.Linear,
                sorted.Select(s => (s.Time, new RgbaF(s.Value.X, s.Value.Y, s.Value.Z, 1f))).ToList(),
                sorted.Select(s => (s.Time, s.Value.W)).ToList());
        }

        public static List<EffectRampStop> ToStops(ColorGradient gradient)
        {
            IEnumerable<float> times = gradient.ColorStops.Select(s => s.Position).Concat(gradient.AlphaStops.Select(s => s.Position));
            var stops = new List<EffectRampStop>();
            foreach (float t in times.Distinct().OrderBy(t => t))
            {
                RgbaF c = gradient.Evaluate(t);
                stops.Add(new EffectRampStop { Time = t, Value = new Vector4(c.R, c.G, c.B, c.A) });
            }
            return stops;
        }

        /// <summary>同じ制御点の並びか(グラデーションを作り直すと選択が外れるので、変わっていなければ作り直さない)。</summary>
        public static bool SameStops(IReadOnlyList<EffectRampStop> a, IReadOnlyList<EffectRampStop> b) =>
            a.Count == b.Count && a.Zip(b).All(p => p.First.Time == p.Second.Time && p.First.Value == p.Second.Value);
    }
}
