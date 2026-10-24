using System;

namespace ZenEditor.Controls
{
    /// <summary>
    /// カラーグレーディングのホイール(Docs/Design/ColorGrading.md §6)の値 ⇄ 円の中の点の対応。
    /// 値はチャンネルごとの rgb(Lift / Gamma / Offset は中立 0、Gain は中立 1)。点は「rgb の偏り」の向き(色相)と大きさ(半径)を表す:
    /// 偏り d = rgb − 中立 から平均を除いた成分が色、平均は点では動かさない(明るさ = master の欄と同じく別の操作)。
    /// 色相の角度は <see cref="HsvWheel"/> と同じ(0° = 赤 = 右、反時計回り)。半径 1 = 偏りの幅(最大 − 最小)が range。
    /// </summary>
    public static class ColorWheelMapping
    {
        /// <summary>rgb → 点(色相 0〜360・半径 0〜1)。偏りが無ければ (0, 0)。</summary>
        public static (double Hue, double Radius) ToWheel(double r, double g, double b, double neutral, double range)
        {
            double dr = r - neutral, dg = g - neutral, db = b - neutral;
            double min = Math.Min(dr, Math.Min(dg, db));
            double max = Math.Max(dr, Math.Max(dg, db));
            double spread = max - min;
            if (spread <= 1e-9 || range <= 0)
            {
                return (0, 0);
            }
            // 偏りを 0〜1 へ(最小 = 0・最大 = 1)にすると、彩度 1 の色と同じ形 = その色相。
            (double hue, _, _) = ColorMath.RgbToHsv((dr - min) / spread, (dg - min) / spread, (db - min) / spread);
            return (hue, Math.Clamp(spread / range, 0, 1));
        }

        /// <summary>
        /// 点 → rgb。偏りの平均(rgb の平均と中立の差)は今の値から引き継ぐ(点の操作で全体の明るさが変わらない)。
        /// </summary>
        public static (double R, double G, double B) FromWheel(double hue, double radius, double currentR, double currentG, double currentB,
            double neutral, double range)
        {
            double mean = (currentR + currentG + currentB) / 3.0 - neutral;
            (double kr, double kg, double kb) = ColorMath.HsvToRgb(hue, 1, 1);
            double kMean = (kr + kg + kb) / 3.0;
            double amount = Math.Clamp(radius, 0, 1) * range; // 彩度 1 の色は 最大 − 最小 = 1 → 偏りの幅 = amount
            return (neutral + mean + (kr - kMean) * amount, neutral + mean + (kg - kMean) * amount, neutral + mean + (kb - kMean) * amount);
        }

        /// <summary>中立へ戻した rgb(偏りの平均も 0。明るさの欄は別)。</summary>
        public static (double R, double G, double B) Reset(double neutral) => (neutral, neutral, neutral);
    }
}
