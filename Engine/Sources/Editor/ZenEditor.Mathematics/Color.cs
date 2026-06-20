namespace ZenEditor.Mathematics
{
    /// <summary>
    /// 8bit/チャンネルの sRGB カラー(C++ <c>Color</c> のミラー、値型)。
    /// パックは C++ と同じ little-endian(R が最下位バイト)。
    /// </summary>
    public record struct Color
    {
        public byte R;
        public byte G;
        public byte B;
        public byte A;

        public Color(byte r, byte g, byte b, byte a = 255) { R = r; G = g; B = b; A = a; }

        /// <summary>R を最下位バイトにパックした 0xAABBGGRR(C++ と同じ並び)。</summary>
        public readonly uint ToPacked() => (uint)(R | (G << 8) | (B << 16) | (A << 24));

        public static Color FromPacked(uint value) =>
            new((byte)(value & 0xFF), (byte)((value >> 8) & 0xFF), (byte)((value >> 16) & 0xFF), (byte)((value >> 24) & 0xFF));

        public readonly LinearColor ToLinear() => LinearColor.FromSrgb(this);

        public static readonly Color White = new(255, 255, 255);
        public static readonly Color Black = new(0, 0, 0);
        public static readonly Color Red = new(255, 0, 0);
        public static readonly Color Green = new(0, 255, 0);
        public static readonly Color Blue = new(0, 0, 255);
        public static readonly Color Transparent = new(0, 0, 0, 0);

        public override readonly string ToString() => $"#{R:X2}{G:X2}{B:X2}{A:X2}";
    }
}
