using System;

namespace ZenEditor.Mathematics
{
    /// <summary>
    /// 線形空間の浮動小数カラー(C++ <c>LinearColor</c> のミラー、値型)。
    /// sRGB の <see cref="Color"/> との相互変換を持つ。
    /// </summary>
    public record struct LinearColor
    {
        public float R;
        public float G;
        public float B;
        public float A;

        public LinearColor(float r, float g, float b, float a = 1.0f) { R = r; G = g; B = b; A = a; }

        public static LinearColor operator +(LinearColor a, LinearColor b) => new(a.R + b.R, a.G + b.G, a.B + b.B, a.A + b.A);
        public static LinearColor operator *(LinearColor c, float s) => new(c.R * s, c.G * s, c.B * s, c.A * s);

        public static LinearColor Lerp(LinearColor a, LinearColor b, float t) =>
            new(MathUtility.Lerp(a.R, b.R, t), MathUtility.Lerp(a.G, b.G, t), MathUtility.Lerp(a.B, b.B, t), MathUtility.Lerp(a.A, b.A, t));

        /// <summary>sRGB の <see cref="Color"/> を線形へ変換する(アルファは線形扱い)。</summary>
        public static LinearColor FromSrgb(Color color) => new(
            SrgbToLinear(color.R / 255.0f),
            SrgbToLinear(color.G / 255.0f),
            SrgbToLinear(color.B / 255.0f),
            color.A / 255.0f);

        /// <summary>線形を sRGB の 8bit <see cref="Color"/> へ変換する。</summary>
        public readonly Color ToSrgb() => new(
            ToByte(LinearToSrgb(R)),
            ToByte(LinearToSrgb(G)),
            ToByte(LinearToSrgb(B)),
            ToByte(A));

        private static float SrgbToLinear(float c) =>
            c <= 0.04045f ? c / 12.92f : MathF.Pow((c + 0.055f) / 1.055f, 2.4f);

        private static float LinearToSrgb(float c) =>
            c <= 0.0031308f ? c * 12.92f : 1.055f * MathF.Pow(c, 1.0f / 2.4f) - 0.055f;

        private static byte ToByte(float c) => (byte)(MathUtility.Clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f);

        public static readonly LinearColor White = new(1.0f, 1.0f, 1.0f, 1.0f);
        public static readonly LinearColor Black = new(0.0f, 0.0f, 0.0f, 1.0f);
        public static readonly LinearColor Red = new(1.0f, 0.0f, 0.0f, 1.0f);
        public static readonly LinearColor Green = new(0.0f, 1.0f, 0.0f, 1.0f);
        public static readonly LinearColor Blue = new(0.0f, 0.0f, 1.0f, 1.0f);
        public static readonly LinearColor Transparent = new(0.0f, 0.0f, 0.0f, 0.0f);

        public override readonly string ToString() => $"({R}, {G}, {B}, {A})";
    }
}
