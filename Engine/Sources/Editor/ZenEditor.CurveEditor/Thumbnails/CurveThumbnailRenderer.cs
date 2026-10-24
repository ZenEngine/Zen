using System;
using System.Linq;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Curve;
using ZenEditor.CurveEditor.Document;

namespace ZenEditor.CurveEditor.Thumbnails
{
    /// <summary>
    /// カーブ資産のサムネイル(エディタ内で描く = ランタイム不要)。
    /// <list type="bullet">
    ///   <item>Float / Vector: カーブの形。時間 = キーの範囲、値 = 評価値の範囲(上下に余白)。Vector は X/Y/Z を軸色で重ねる。</item>
    ///   <item>LinearColor: 時間に沿ったグラデーション(線形 → sRGB。アルファは JPEG 化で市松の上に合成)。</item>
    /// </list>
    /// 評価と色の変換はエディタと同じ <see cref="CurveAssetDocument"/>(読み込み時の Auto 接線の再計算・プレビュー帯と同じ
    /// <see cref="CurveAssetDocument.DisplayColorAt"/>)。**背景スレッドで呼ばれるので Avalonia の型(ビュー・ブラシ)に触れない**。
    /// 画像は焼き込みなのでテーマに依らない固定色(暗色テーマの値)で描く。
    /// </summary>
    public sealed class CurveThumbnailRenderer : ILocalThumbnailRenderer
    {
        public const int Size = 256;

        private static readonly AssetTypeId FloatType = AssetTypeId.Of(typeof(CurveFloatAsset));
        private static readonly AssetTypeId VectorType = AssetTypeId.Of(typeof(CurveVectorAsset));
        private static readonly AssetTypeId ColorType = AssetTypeId.Of(typeof(CurveLinearColorAsset));

        // エディタのカーブパレット(軸色 X/Y/Z + アクセント)と背景・ゼロ線。
        private static readonly (byte R, byte G, byte B) Background = (0x1A, 0x1D, 0x1F);
        private static readonly (byte R, byte G, byte B) ZeroLine = (0x3A, 0x3F, 0x44);
        private static readonly (byte R, byte G, byte B) Accent = (0x8F, 0xB7, 0xE0);
        private static readonly (byte R, byte G, byte B)[] AxisColors = { (0xD8, 0x5A, 0x5A), (0x7D, 0xBE, 0x5A), (0x5A, 0x8C, 0xD8) };

        private const double Margin = 16;      // 描画域の周りの余白(px)
        private const double LineWidth = 5;    // タイルは縮小表示されるので太め
        private const double ValuePadding = 0.12;

        public bool CanRender(AssetTypeId typeId) => typeId == FloatType || typeId == VectorType || typeId == ColorType;

        public LocalThumbnail? Render(Asset asset)
        {
            if (asset is not CurveAssetBase curve)
            {
                return null;
            }
            var doc = new CurveAssetDocument(curve);
            (double start, double end) = TimeRange(doc);
            return curve is CurveLinearColorAsset ? RenderGradient(doc, start, end) : RenderCurves(doc, start, end);
        }

        /// <summary>全チャンネルのキーの範囲(秒)。キーが 1 つ以下なら前後 0.5 秒。</summary>
        private static (double Start, double End) TimeRange(CurveAssetDocument doc)
        {
            long[] ticks = doc.Channels.SelectMany(c => c.Keys).Select(k => k.Tick).ToArray();
            if (ticks.Length == 0)
            {
                return (0, 1);
            }
            double start = doc.Rate.TicksToSeconds(ticks.Min());
            double end = doc.Rate.TicksToSeconds(ticks.Max());
            return end - start > 1e-9 ? (start, end) : (start - 0.5, start + 0.5);
        }

        private static LocalThumbnail RenderGradient(CurveAssetDocument doc, double start, double end)
        {
            var rgba = new byte[Size * Size * 4];
            for (int x = 0; x < Size; x++)
            {
                double seconds = start + (end - start) * (x + 0.5) / Size;
                (byte r, byte g, byte b, byte a) = doc.DisplayColorAt(seconds);
                for (int y = 0; y < Size; y++)
                {
                    int i = (y * Size + x) * 4;
                    rgba[i] = r;
                    rgba[i + 1] = g;
                    rgba[i + 2] = b;
                    rgba[i + 3] = a;
                }
            }
            return new LocalThumbnail(rgba, Size, Size);
        }

        private static LocalThumbnail RenderCurves(CurveAssetDocument doc, double start, double end)
        {
            var rgba = new byte[Size * Size * 4];
            for (int i = 0; i < rgba.Length; i += 4)
            {
                rgba[i] = Background.R;
                rgba[i + 1] = Background.G;
                rgba[i + 2] = Background.B;
                rgba[i + 3] = 255;
            }

            // 各チャンネルを列ごとに評価(描画域の幅ぶん)。
            double left = Margin, right = Size - Margin, top = Margin, bottom = Size - Margin;
            int columns = (int)(right - left) + 1;
            var samples = new float[doc.ChannelCount][];
            for (int c = 0; c < doc.ChannelCount; c++)
            {
                samples[c] = new float[columns];
                for (int x = 0; x < columns; x++)
                {
                    samples[c][x] = doc.Evaluate(c, start + (end - start) * x / (columns - 1));
                }
            }
            double min = samples.Min(s => s.Min());
            double max = samples.Max(s => s.Max());
            if (!double.IsFinite(min) || !double.IsFinite(max))
            {
                return new LocalThumbnail(rgba, Size, Size);
            }
            if (max - min < 1e-6)
            {
                min -= 1;
                max += 1;
            }
            double pad = (max - min) * ValuePadding;
            min -= pad;
            max += pad;
            double ToY(double v) => bottom - (v - min) / (max - min) * (bottom - top);

            // 値 0 の線(範囲内なら)。
            if (min < 0 && max > 0)
            {
                int y0 = (int)Math.Round(ToY(0));
                for (int x = 0; x < Size; x++)
                {
                    Blend(rgba, x, y0, ZeroLine, 1);
                }
            }

            // Vector は X/Y/Z を軸色で、Float はアクセント。後のチャンネルほど手前。
            var coverage = new float[Size * Size];
            for (int c = 0; c < doc.ChannelCount; c++)
            {
                Array.Clear(coverage);
                for (int x = 1; x < columns; x++)
                {
                    StrokeSegment(coverage, left + x - 1, ToY(samples[c][x - 1]), left + x, ToY(samples[c][x]), LineWidth * 0.5);
                }
                (byte R, byte G, byte B) color = doc.ChannelCount == 1 ? Accent : AxisColors[c % AxisColors.Length];
                for (int y = 0; y < Size; y++)
                {
                    for (int x = 0; x < Size; x++)
                    {
                        float a = coverage[y * Size + x];
                        if (a > 0) { Blend(rgba, x, y, color, a); }
                    }
                }
            }
            return new LocalThumbnail(rgba, Size, Size);
        }

        /// <summary>太さのある線分の被覆率(アンチエイリアス)を足し込む。つなぎ目で濃くならないよう最大値を取る。</summary>
        private static void StrokeSegment(float[] coverage, double x0, double y0, double x1, double y1, double halfWidth)
        {
            int minX = Math.Max(0, (int)Math.Floor(Math.Min(x0, x1) - halfWidth - 1));
            int maxX = Math.Min(Size - 1, (int)Math.Ceiling(Math.Max(x0, x1) + halfWidth + 1));
            int minY = Math.Max(0, (int)Math.Floor(Math.Min(y0, y1) - halfWidth - 1));
            int maxY = Math.Min(Size - 1, (int)Math.Ceiling(Math.Max(y0, y1) + halfWidth + 1));
            double dx = x1 - x0, dy = y1 - y0;
            double lengthSq = dx * dx + dy * dy;
            for (int y = minY; y <= maxY; y++)
            {
                for (int x = minX; x <= maxX; x++)
                {
                    double px = x + 0.5 - x0, py = y + 0.5 - y0;
                    double t = lengthSq > 0 ? Math.Clamp((px * dx + py * dy) / lengthSq, 0, 1) : 0;
                    double ex = px - t * dx, ey = py - t * dy;
                    double distance = Math.Sqrt(ex * ex + ey * ey);
                    float a = (float)Math.Clamp(halfWidth + 0.5 - distance, 0, 1);
                    int i = y * Size + x;
                    if (a > coverage[i]) { coverage[i] = a; }
                }
            }
        }

        private static void Blend(byte[] rgba, int x, int y, (byte R, byte G, byte B) color, float alpha)
        {
            if ((uint)x >= Size || (uint)y >= Size) { return; }
            int i = (y * Size + x) * 4;
            rgba[i] = (byte)Math.Round(rgba[i] + (color.R - rgba[i]) * alpha);
            rgba[i + 1] = (byte)Math.Round(rgba[i + 1] + (color.G - rgba[i + 1]) * alpha);
            rgba[i + 2] = (byte)Math.Round(rgba[i + 2] + (color.B - rgba[i + 2]) * alpha);
        }
    }
}
