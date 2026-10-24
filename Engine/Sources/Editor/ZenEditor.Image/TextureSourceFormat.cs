namespace ZenEditor.Image
{
    /// <summary>
    /// ソーステクスチャのピクセル形式(import 時に確定)。cook(AOT)も参照する。
    /// <para>
    /// import は<b>元ファイルのチャンネル数とビット深度を保つ</b>。8bit へ潰すのは cook の符号化時点。
    /// これがないと 16bit ハイトマップや HDR(float)が取り込みの時点で失われ、cook 側で BC4/BC6H を
    /// 足しても意味が無くなる。数値は wire 値(payload に載る)なので既存値は動かさない。
    /// </para>
    /// <para>バイト並びはいずれもリトルエンディアン・左上原点・行優先。</para>
    /// </summary>
    public enum TextureSourceFormat : byte
    {
        /// <summary>8bit 4ch(1px = 4B)。従来の既定。</summary>
        RGBA8 = 1,

        /// <summary>8bit 1ch(1px = 1B)。グレースケール PNG/TGA。マスク・AO・粗さ単体。</summary>
        G8 = 2,

        /// <summary>16bit 1ch(1px = 2B)。16bit グレースケール PNG。ハイトマップ。</summary>
        G16 = 3,

        /// <summary>16bit 4ch(1px = 8B)。16bit PNG。</summary>
        RGBA16 = 4,

        /// <summary>half float 4ch(1px = 8B)。</summary>
        RGBA16F = 5,

        /// <summary>float 4ch(1px = 16B)。.hdr / .exr の取り込み結果。</summary>
        RGBA32F = 6,
    }

    /// <summary><see cref="TextureSourceFormat"/> の形(バイト数・チャンネル数)。</summary>
    public static class TextureSourceFormatInfo
    {
        /// <summary>1 ピクセルのバイト数。</summary>
        public static int BytesPerPixel(TextureSourceFormat format) => format switch
        {
            TextureSourceFormat.G8 => 1,
            TextureSourceFormat.G16 => 2,
            TextureSourceFormat.RGBA16 => 8,
            TextureSourceFormat.RGBA16F => 8,
            TextureSourceFormat.RGBA32F => 16,
            _ => 4,
        };

        /// <summary>cook の CLI(--srcformat)へ渡す名前。C++ texcook の解釈と 1 対 1。</summary>
        public static string ToCommandLineName(TextureSourceFormat format) => format switch
        {
            TextureSourceFormat.G8 => "g8",
            TextureSourceFormat.G16 => "g16",
            TextureSourceFormat.RGBA16 => "rgba16",
            TextureSourceFormat.RGBA16F => "rgba16f",
            TextureSourceFormat.RGBA32F => "rgba32f",
            _ => "rgba8",
        };

        /// <summary>float(HDR)ソースか。cook が BC6H 経路を選べる形式。</summary>
        public static bool IsFloat(TextureSourceFormat format)
            => format is TextureSourceFormat.RGBA16F or TextureSourceFormat.RGBA32F;
    }
}
