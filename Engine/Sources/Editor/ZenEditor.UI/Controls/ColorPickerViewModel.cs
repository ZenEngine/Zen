using System;
using Avalonia.Media;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Mathematics;

namespace ZenEditor.UI.Controls
{
    /// <summary>
    /// ColorPicker の状態。真値は LinearColor(線形 RGBA 0-1)。R/G/B/A は線形 0-1、HSV は sRGB から導出、
    /// Hex は sRGB。どれを編集しても他が連動する(再入は <see cref="_updating"/> で防止)。
    /// </summary>
    public sealed partial class ColorPickerViewModel : ObservableObject
    {
        private bool _updating;

        public ColorPickerViewModel() => SetLinear(1f, 1f, 1f, 1f);

        // ---- 線形 RGBA(0-1)。表示・編集はこの値。 ----
        [ObservableProperty] public partial float R { get; set; }
        [ObservableProperty] public partial float G { get; set; }
        [ObservableProperty] public partial float B { get; set; }
        [ObservableProperty] public partial float A { get; set; }

        // ---- HSV(H:0-360, S/V:0-1)。sRGB から導出。 ----
        [ObservableProperty] public partial double Hue { get; set; }
        [ObservableProperty] public partial double Sat { get; set; }
        [ObservableProperty] public partial double Val { get; set; }

        // ---- Hex(sRGB)/ スウォッチ(sRGB 表示色)/ 真値。 ----
        [ObservableProperty] public partial string Hex { get; set; } = "#FFFFFF";
        [ObservableProperty] public partial IBrush Swatch { get; set; } = Brushes.White;
        [ObservableProperty] public partial LinearColor Color { get; set; }

        /// <summary>外部から線形色を設定(双方向バインドのソース更新用)。</summary>
        public void SetLinear(float r, float g, float b, float a)
        {
            if (_updating) { return; }
            _updating = true;
            try
            {
                R = r; G = g; B = b; A = a;
                SyncFromLinear(updateHsv: true);
            }
            finally { _updating = false; }
        }

        // R/G/B/A 編集 → 派生をすべて更新(HSV 含む)。
        partial void OnRChanged(float value) => Edit(() => SyncFromLinear(true));
        partial void OnGChanged(float value) => Edit(() => SyncFromLinear(true));
        partial void OnBChanged(float value) => Edit(() => SyncFromLinear(true));
        partial void OnAChanged(float value) => Edit(() => SyncFromLinear(true));

        // HSV 編集 → 線形へ反映(HSV 自体は保持=彩度0でも色相が飛ばない)。
        partial void OnHueChanged(double value) => Edit(ApplyHsv);
        partial void OnSatChanged(double value) => Edit(ApplyHsv);
        partial void OnValChanged(double value) => Edit(ApplyHsv);

        // Hex 編集 → 解析して線形へ。
        partial void OnHexChanged(string value) => Edit(ApplyHex);

        // 外部 Color 設定 → 線形へ展開。
        partial void OnColorChanged(LinearColor value) => Edit(() =>
        {
            R = value.R; G = value.G; B = value.B; A = value.A;
            SyncFromLinear(true);
        });

        private void Edit(Action action)
        {
            if (_updating) { return; }
            _updating = true;
            try { action(); }
            finally { _updating = false; }
        }

        private void SyncFromLinear(bool updateHsv)
        {
            float sr = ColorMath.LinearToSrgb(R), sg = ColorMath.LinearToSrgb(G), sb = ColorMath.LinearToSrgb(B);
            if (updateHsv)
            {
                (double h, double s, double v) = ColorMath.RgbToHsv(sr, sg, sb);
                Hue = h; Sat = s; Val = v;
            }
            byte br = ColorMath.ToByte(sr), bg = ColorMath.ToByte(sg), bb = ColorMath.ToByte(sb), ba = ColorMath.ToByte(A);
            Hex = ColorMath.ToHex(br, bg, bb, ba);
            Swatch = new SolidColorBrush(Avalonia.Media.Color.FromArgb(ba, br, bg, bb));
            Color = new LinearColor(R, G, B, A);
        }

        private void ApplyHsv()
        {
            (double sr, double sg, double sb) = ColorMath.HsvToRgb(Hue, Sat, Val);
            R = ColorMath.SrgbToLinear((float)sr);
            G = ColorMath.SrgbToLinear((float)sg);
            B = ColorMath.SrgbToLinear((float)sb);
            SyncFromLinear(updateHsv: false);
        }

        private void ApplyHex()
        {
            if (ColorMath.TryParseHex(Hex, out byte r, out byte g, out byte b, out byte a))
            {
                R = ColorMath.SrgbToLinear(r / 255f);
                G = ColorMath.SrgbToLinear(g / 255f);
                B = ColorMath.SrgbToLinear(b / 255f);
                A = a / 255f;
                SyncFromLinear(true);
            }
        }
    }
}
