using Avalonia.Media;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 線形 RGBA(各 0-1 の float)。<see cref="ColorView"/> / <see cref="ColorPickerButton"/> の公開値。
    /// ウィジェット集はエンジンの数学型を知らないので、ホスト側(詳細パネル等)が自分の色型と相互変換する。
    /// sRGB 8bit との変換は <see cref="ColorMath"/> のガンマ規約に従う。
    /// </summary>
    public readonly record struct RgbaF(float R, float G, float B, float A)
    {
        public static RgbaF White => new(1f, 1f, 1f, 1f);

        public static RgbaF Black => new(0f, 0f, 0f, 1f);

        /// <summary>sRGB 8bit(Avalonia の <see cref="Color"/>)へ。表示用。</summary>
        public Color ToSrgb() => Color.FromArgb(
            ColorMath.ToByte(A),
            ColorMath.ToByte(ColorMath.LinearToSrgb(R)),
            ColorMath.ToByte(ColorMath.LinearToSrgb(G)),
            ColorMath.ToByte(ColorMath.LinearToSrgb(B)));

        /// <summary>sRGB 8bit(Avalonia の <see cref="Color"/>)から線形へ。</summary>
        public static RgbaF FromSrgb(Color c) => new(
            ColorMath.SrgbToLinear(c.R / 255f),
            ColorMath.SrgbToLinear(c.G / 255f),
            ColorMath.SrgbToLinear(c.B / 255f),
            c.A / 255f);
    }
}
