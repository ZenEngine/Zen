using System;
using System.Collections.Generic;
using System.Globalization;

namespace ZenEditor.Controls.Curves
{
    /// <summary>値軸の目盛り 1 本。</summary>
    public readonly record struct ValueTick(double Value, double Y, string Label);

    /// <summary>
    /// カーブエディタの縦軸(値)の可視範囲(UI 非依存)。時間軸(TimeViewport)と対になる。
    /// ピクセル座標は上が 0(画面座標)で、値が大きいほど上に描く。
    /// </summary>
    public sealed class ValueAxis
    {
        public const double MinRange = 1e-6;
        public const double MaxRange = 1e12;

        private double _min = -1;
        private double _max = 1;
        private double _pixelHeight = 1;
        private bool _hasPixelHeight;

        public event Action? Changed;

        public double Min => _min;
        public double Max => _max;
        public double Range => _max - _min;

        /// <summary>描画高さ(px)。初回は範囲を保ち、以後は下端と拡大率を保つ。</summary>
        public double PixelHeight
        {
            get => _pixelHeight;
            set
            {
                double h = value > 0 && double.IsFinite(value) ? value : 1;
                if (h == _pixelHeight) { return; }
                if (!_hasPixelHeight)
                {
                    _hasPixelHeight = true;
                    _pixelHeight = h;
                    Changed?.Invoke();
                    return;
                }
                double vpp = Range / _pixelHeight;
                _pixelHeight = h;
                SetRangeCore(_min, _min + vpp * h);
            }
        }

        public double PixelsPerValue => _pixelHeight / Range;
        public double ValuesPerPixel => Range / _pixelHeight;

        public double ValueToPixel(double value) => (_max - value) * PixelsPerValue;
        public double PixelToValue(double y) => _max - y * ValuesPerPixel;

        public void SetRange(double min, double max)
        {
            if (max < min) { (min, max) = (max, min); }
            if (max - min < MinRange) { double c = (min + max) * 0.5; min = c - MinRange * 0.5; max = c + MinRange * 0.5; }
            SetRangeCore(min, max);
        }

        /// <summary>
        /// 縦スクロール(ピクセル)。正 = 内容が画面の下へ動く(掴んで下へ引いた量)= 可視範囲は大きい値の側へずれる。
        /// 時間軸の <see cref="Timeline.TimeViewport.Pan"/> が「正 = 範囲が未来側へ」なのと対になる(どちらも「掴んだ内容の移動量の逆」ではなく
        /// 「範囲の移動」で定義。ビューはドラッグ量の符号を反転して渡す)。
        /// </summary>
        public void Pan(double deltaPixels)
        {
            if (deltaPixels == 0 || !double.IsFinite(deltaPixels)) { return; }
            double dv = deltaPixels * ValuesPerPixel;
            SetRangeCore(_min + dv, _max + dv);
        }

        /// <summary>ピクセル位置 <paramref name="pivotY"/> の値を固定して拡大率を変える(factor &gt; 1 = 拡大)。</summary>
        public void ZoomAt(double pivotY, double factor)
        {
            if (factor <= 0 || !double.IsFinite(factor) || factor == 1) { return; }
            double pivot = PixelToValue(pivotY);
            double newVpp = Math.Clamp(ValuesPerPixel / factor, MinRange / _pixelHeight, MaxRange / _pixelHeight);
            double max = pivot + pivotY * newVpp;
            SetRangeCore(max - newVpp * _pixelHeight, max);
        }

        /// <summary><see cref="ZoomAt"/> に <paramref name="factor"/> を渡したとき実際に掛かる倍率(値域の上下限で頭打ちの分を除く)。</summary>
        public double AchievableZoomFactor(double factor)
        {
            if (factor <= 0 || !double.IsFinite(factor) || ValuesPerPixel <= 0 || _pixelHeight <= 0) { return 1; }
            double newVpp = Math.Clamp(ValuesPerPixel / factor, MinRange / _pixelHeight, MaxRange / _pixelHeight);
            return ValuesPerPixel / newVpp;
        }

        /// <summary>値の区間を余白付きで収める。区間が 0 幅なら ±1 を見せる。</summary>
        public void FrameRange(double min, double max, double paddingFraction = 0.1)
        {
            if (max < min) { (min, max) = (max, min); }
            double len = max - min;
            if (len < MinRange)
            {
                min -= 1;
                max += 1;
                len = max - min;
            }
            double pad = len * Math.Max(0, paddingFraction);
            SetRange(min - pad, max + pad);
        }

        /// <summary>1-2-5 系列の目盛り(ラベル間隔 ≥ <paramref name="minSpacingPixels"/>)。</summary>
        public List<ValueTick> ComputeTicks(double minSpacingPixels = 40)
        {
            var result = new List<ValueTick>();
            double minValues = minSpacingPixels * ValuesPerPixel;
            if (minValues <= 0 || !double.IsFinite(minValues)) { return result; }
            double step = Math.Pow(10, Math.Floor(Math.Log10(minValues)));
            foreach (double m in new[] { 1, 2, 5, 10 })
            {
                if (step * m >= minValues) { step *= m; break; }
            }
            long i0 = (long)Math.Floor(_min / step);
            long i1 = (long)Math.Ceiling(_max / step);
            for (long i = i0; i <= i1; i++)
            {
                double v = i * step;
                double y = ValueToPixel(v);
                if (y < -1 || y > _pixelHeight + 1) { continue; }
                result.Add(new ValueTick(v, y, FormatValue(v, step)));
            }
            return result;
        }

        public static string FormatValue(double v, double step)
        {
            int decimals = step >= 1 ? 0 : Math.Min(6, (int)Math.Ceiling(-Math.Log10(step)));
            return Math.Round(v, decimals).ToString("F" + decimals, CultureInfo.InvariantCulture);
        }

        private void SetRangeCore(double min, double max)
        {
            if (!double.IsFinite(min) || !double.IsFinite(max)) { return; }
            if (max - min > MaxRange) { max = min + MaxRange; }
            if (min == _min && max == _max) { return; }
            _min = min;
            _max = max;
            Changed?.Invoke();
        }
    }
}
