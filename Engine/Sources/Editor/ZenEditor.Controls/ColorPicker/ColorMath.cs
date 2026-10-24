using System;
using System.Globalization;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 色変換ユーティリティ。線形↔sRGB(0-1)、RGB(0-1)↔HSV(H:0-360, S/V:0-1。空間は呼び出し側が決める —
    /// ColorView は線形 RGB に対して使う)、Hex(RRGGBBAA)。
    /// </summary>
    public static class ColorMath
    {
        public static float LinearToSrgb(float c) =>
            c <= 0.0031308f ? 12.92f * c : 1.055f * MathF.Pow(MathF.Max(c, 0f), 1f / 2.4f) - 0.055f;

        public static float SrgbToLinear(float c) =>
            c <= 0.04045f ? c / 12.92f : MathF.Pow((c + 0.055f) / 1.055f, 2.4f);

        /// <summary>RGB(0-1) → HSV(H:0-360, S/V:0-1)。空間非依存(線形を渡せば線形 HSV)。</summary>
        public static (double H, double S, double V) RgbToHsv(double r, double g, double b)
        {
            double max = Math.Max(r, Math.Max(g, b));
            double min = Math.Min(r, Math.Min(g, b));
            double d = max - min;
            double h = 0;
            if (d > 1e-9)
            {
                if (max == r) { h = 60 * (((g - b) / d) % 6); }
                else if (max == g) { h = 60 * (((b - r) / d) + 2); }
                else { h = 60 * (((r - g) / d) + 4); }
            }
            if (h < 0) { h += 360; }
            double s = max <= 1e-9 ? 0 : d / max;
            return (h, s, max);
        }

        /// <summary>HSV → RGB(0-1)。空間非依存(<see cref="RgbToHsv"/> の逆)。</summary>
        public static (double R, double G, double B) HsvToRgb(double h, double s, double v)
        {
            h = ((h % 360) + 360) % 360;
            double c = v * s;
            double x = c * (1 - Math.Abs(((h / 60.0) % 2) - 1));
            double m = v - c;
            double r, g, b;
            if (h < 60) { r = c; g = x; b = 0; }
            else if (h < 120) { r = x; g = c; b = 0; }
            else if (h < 180) { r = 0; g = c; b = x; }
            else if (h < 240) { r = 0; g = x; b = c; }
            else if (h < 300) { r = x; g = 0; b = c; }
            else { r = c; g = 0; b = x; }
            return (r + m, g + m, b + m);
        }

        public static byte ToByte(double c01) => (byte)Math.Clamp((int)Math.Round(c01 * 255.0), 0, 255);

        /// <summary>RRGGBBAA(常に 8 桁・'#' 無し・アルファ省略なし)。UE の Hex 欄と同じ表記。</summary>
        public static string ToHex(byte r, byte g, byte b, byte a) =>
            $"{r:X2}{g:X2}{b:X2}{a:X2}";

        /// <summary>RRGGBB(6 桁・'#' 無し)。アルファを扱わない(RGB のみの)ピッカー向け。</summary>
        public static string ToHexRgb(byte r, byte g, byte b) =>
            $"{r:X2}{g:X2}{b:X2}";

        public static bool TryParseHex(string text, out byte r, out byte g, out byte b, out byte a)
        {
            r = g = b = 0;
            a = 255;
            string s = (text ?? string.Empty).Trim().TrimStart('#');
            if (s.Length != 6 && s.Length != 8)
            {
                return false;
            }
            const NumberStyles hex = NumberStyles.HexNumber;
            if (byte.TryParse(s.Substring(0, 2), hex, CultureInfo.InvariantCulture, out r)
                && byte.TryParse(s.Substring(2, 2), hex, CultureInfo.InvariantCulture, out g)
                && byte.TryParse(s.Substring(4, 2), hex, CultureInfo.InvariantCulture, out b))
            {
                if (s.Length == 8)
                {
                    byte.TryParse(s.Substring(6, 2), hex, CultureInfo.InvariantCulture, out a);
                }
                return true;
            }
            return false;
        }
    }
}
