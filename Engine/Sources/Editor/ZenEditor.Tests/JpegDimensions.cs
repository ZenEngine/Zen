namespace ZenEditor.Tests
{
    /// <summary>JPEG バイト列の SOF マーカーから width/height を読むだけの検証用ヘルパ。</summary>
    internal static class JpegDimensions
    {
        public static bool TryGet(byte[] jpeg, out int width, out int height)
        {
            width = 0;
            height = 0;
            if (jpeg.Length < 4 || jpeg[0] != 0xFF || jpeg[1] != 0xD8)
            {
                return false; // SOI 無し
            }

            int pos = 2;
            while (pos + 9 < jpeg.Length)
            {
                if (jpeg[pos] != 0xFF)
                {
                    pos++;
                    continue;
                }
                byte marker = jpeg[pos + 1];
                // SOF0..SOF3(baseline/progressive 等)。C4(DHT)/C8/CC は除外。
                if (marker >= 0xC0 && marker <= 0xC3)
                {
                    height = (jpeg[pos + 5] << 8) | jpeg[pos + 6];
                    width = (jpeg[pos + 7] << 8) | jpeg[pos + 8];
                    return true;
                }
                if (marker == 0xD8 || marker == 0xD9 || (marker >= 0xD0 && marker <= 0xD7))
                {
                    pos += 2; // マーカーのみ(長さ無し)
                    continue;
                }
                int length = (jpeg[pos + 2] << 8) | jpeg[pos + 3];
                pos += 2 + length;
            }
            return false;
        }
    }
}
