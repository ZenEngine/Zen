using System;

namespace ZenEditor.Controls.Timeline
{
    /// <summary>
    /// 時間軸のレート(1 秒あたりの tick 数)を有理数で表す。例: 30/1、24000/1001。
    /// 時刻の蓄積は常に整数 tick で行い、秒との変換はこの構造体でだけ行う(丸めの入口を 1 箇所にする)。
    /// </summary>
    public readonly record struct TimeRate(uint Numerator, uint Denominator)
    {
        public static readonly TimeRate Fps24 = new(24, 1);
        public static readonly TimeRate Fps30 = new(30, 1);
        public static readonly TimeRate Fps60 = new(60, 1);
        public static readonly TimeRate Ntsc = new(24000, 1001);

        /// <summary>1 秒あたりの tick 数(実数)。</summary>
        public double TicksPerSecond => Denominator == 0 ? 0 : (double)Numerator / Denominator;

        public bool IsValid => Numerator > 0 && Denominator > 0;

        public double TicksToSeconds(double ticks) => ticks * Denominator / Numerator;

        public double SecondsToTicks(double seconds) => seconds * Numerator / Denominator;

        /// <summary>秒 → 最近傍の整数 tick。</summary>
        public long SecondsToTickRounded(double seconds) => (long)Math.Round(SecondsToTicks(seconds));

        public override string ToString() => Denominator == 1 ? $"{Numerator}" : $"{Numerator}/{Denominator}";
    }
}
