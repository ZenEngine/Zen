using System.Linq;
using Xunit;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Curve;
using ZenEditor.CurveEditor.Thumbnails;

namespace ZenEditor.Tests
{
    /// <summary>カーブ資産のサムネイル: Float / Vector は形、Color はグラデーション。</summary>
    public class CurveThumbnailRendererTests
    {
        private static readonly CurveThumbnailRenderer Renderer = new();

        /// <summary>チャンネルごとに 0 → 1 秒の線形 2 キー(資産の既定レート)。</summary>
        private static T Ramp<T>(T asset, float[] from, float[] to) where T : CurveAssetBase
        {
            long end = (long)asset.EffectiveRate.Numerator / asset.EffectiveRate.Denominator;
            asset.Channels = from.Select((v, i) => new CurveAssetChannel
            {
                Keys =
                {
                    new CurveAssetKey { Tick = 0, Value = v, Interpolation = CurveAssetInterpolation.Linear },
                    new CurveAssetKey { Tick = end, Value = to[i], Interpolation = CurveAssetInterpolation.Linear },
                },
            }).ToList();
            return asset;
        }

        private static (byte R, byte G, byte B, byte A) Pixel(LocalThumbnail t, int x, int y)
        {
            int i = (y * t.Width + x) * 4;
            return (t.Rgba[i], t.Rgba[i + 1], t.Rgba[i + 2], t.Rgba[i + 3]);
        }

        /// <summary>列 x で最も明るい行(= 線の位置)。</summary>
        private static int BrightestRow(LocalThumbnail t, int x) =>
            Enumerable.Range(0, t.Height).OrderByDescending(y => { var p = Pixel(t, x, y); return p.R + p.G + p.B; }).First();

        [Fact]
        public void HandlesTheThreeCurveTypesOnly()
        {
            Assert.True(Renderer.CanRender(AssetTypeId.Of(typeof(CurveFloatAsset))));
            Assert.True(Renderer.CanRender(AssetTypeId.Of(typeof(CurveVectorAsset))));
            Assert.True(Renderer.CanRender(AssetTypeId.Of(typeof(CurveLinearColorAsset))));
            Assert.False(Renderer.CanRender(AssetTypeId.Of(typeof(LevelAsset))));
        }

        [Fact]
        public void Float_DrawsTheShape_RisingLeftToRight()
        {
            CurveFloatAsset asset = Ramp(new CurveFloatAsset(), [0f], [5f]);
            LocalThumbnail t = Renderer.Render(asset)!;
            Assert.Equal((CurveThumbnailRenderer.Size, CurveThumbnailRenderer.Size), (t.Width, t.Height));

            int yLeft = BrightestRow(t, 20);
            int yRight = BrightestRow(t, t.Width - 20);
            Assert.True(yLeft > yRight + t.Height / 2, $"左 {yLeft} / 右 {yRight}"); // 画面は下向き = 上がっている
            Assert.Equal((0x1A, 0x1D, 0x1F, 255), Pixel(t, 2, 2)); // 背景
        }

        [Fact]
        public void Vector_DrawsEachAxisInItsColor()
        {
            CurveVectorAsset asset = Ramp(new CurveVectorAsset(), [0f, 1f, 2f], [0f, 1f, 2f]); // 3 本の水平線(X < Y < Z)
            LocalThumbnail t = Renderer.Render(asset)!;
            var colors = Enumerable.Range(0, t.Height).Select(y => Pixel(t, t.Width / 2, y)).ToList();
            Assert.Contains(colors, p => p.R > 0xC0 && p.G < 0x80);   // X = 赤
            Assert.Contains(colors, p => p.G > 0xB0 && p.R < 0x90);   // Y = 緑
            Assert.Contains(colors, p => p.B > 0xC0 && p.R < 0x70);   // Z = 青
            int yx = colors.FindIndex(p => p.R > 0xC0 && p.G < 0x80);
            int yz = colors.FindIndex(p => p.B > 0xC0 && p.R < 0x70);
            Assert.True(yz < yx);                                      // Z(2)は X(0)より上
        }

        [Fact]
        public void Color_IsAGradientInSrgb_WithAlpha()
        {
            CurveLinearColorAsset asset = Ramp(new CurveLinearColorAsset(), [1f, 0f, 0f, 1f], [0f, 0f, 1f, 0.5f]); // 赤(不透明)→ 青(半透明)
            LocalThumbnail t = Renderer.Render(asset)!;
            (byte R, byte G, byte B, byte A) left = Pixel(t, 0, t.Height / 2);
            (byte R, byte G, byte B, byte A) right = Pixel(t, t.Width - 1, t.Height / 2);
            Assert.True(left.R > 250 && left.B < 10 && left.A == 255);
            Assert.True(right.B > 250 && right.R < 10);
            Assert.InRange(right.A, 125, 132);
            // 中央: 線形 0.5 → sRGB ≈ 188(線形のまま 128 にしない = エディタのプレビュー帯と同じ見え方)。
            var mid = Pixel(t, t.Width / 2, 0);
            Assert.InRange(mid.R, 180, 196);
            Assert.InRange(mid.B, 180, 196);
            Assert.Equal(Pixel(t, t.Width / 2, 0), Pixel(t, t.Width / 2, t.Height - 1)); // 縦は一様
        }

        [Fact]
        public void EmptyOrSingleKeyCurves_StillRender()
        {
            var empty = new CurveFloatAsset();
            Assert.NotNull(Renderer.Render(empty));
            var single = new CurveFloatAsset();
            single.Channels = new() { new CurveAssetChannel { Keys = { new CurveAssetKey { Tick = 0, Value = 3 } } } };
            Assert.NotNull(Renderer.Render(single));
        }
    }
}
