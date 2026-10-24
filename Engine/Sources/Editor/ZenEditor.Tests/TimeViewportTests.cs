using System.Linq;
using Xunit;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Tests
{
    /// <summary>
    /// TimeViewport(時間軸の可視範囲状態)の純関数的な振る舞い。写像・ズーム/パン・スナップ・
    /// 目盛り選択・ラベル書式を UI なしで検証する。
    /// </summary>
    public class TimeViewportTests
    {
        private static TimeViewport Make(double width = 1000, double start = 0, double end = 100)
        {
            var vp = new TimeViewport { PixelWidth = width };
            vp.SetRange(start, end);
            return vp;
        }

        [Fact]
        public void Mapping_TickPixel_Roundtrip()
        {
            TimeViewport vp = Make(1000, 0, 100);
            Assert.Equal(10, vp.PixelsPerTick, 9);
            Assert.Equal(500, vp.TickToPixel(50), 9);
            Assert.Equal(50, vp.PixelToTick(500), 9);
            Assert.Equal(-10, vp.TickToPixel(-1), 9);
        }

        [Fact]
        public void PixelWidth_Change_KeepsStartAndZoom()
        {
            TimeViewport vp = Make(1000, 20, 120);
            double tpp = vp.TicksPerPixel;
            vp.PixelWidth = 500;
            Assert.Equal(20, vp.ViewStart, 9);
            Assert.Equal(tpp, vp.TicksPerPixel, 9);
            Assert.Equal(70, vp.ViewEnd, 9); // 右端が縮む
        }

        [Fact]
        public void ZoomAt_KeepsPivotTickUnderCursor()
        {
            TimeViewport vp = Make(1000, 0, 100);
            double pivotTick = vp.PixelToTick(300);
            vp.ZoomAt(300, 2);
            Assert.Equal(50, vp.ViewLengthTicks, 9);
            Assert.Equal(pivotTick, vp.PixelToTick(300), 9);
            vp.ZoomAt(300, 0.5);
            Assert.Equal(100, vp.ViewLengthTicks, 9);
            Assert.Equal(0, vp.ViewStart, 9);
        }

        [Fact]
        public void ZoomAt_ClampsToMinTicksPerPixel()
        {
            TimeViewport vp = Make(1000, 0, 100);
            vp.ZoomAt(0, 1e12);
            Assert.Equal(TimeViewport.MinTicksPerPixel, vp.TicksPerPixel, 12);
        }

        [Fact]
        public void Pan_MovesByPixels_AndScrollLimitsClamp()
        {
            TimeViewport vp = Make(1000, 0, 100);
            vp.Pan(100);
            Assert.Equal(10, vp.ViewStart, 9);
            Assert.Equal(110, vp.ViewEnd, 9);

            vp.SetScrollLimits(0, 150);
            vp.Pan(10_000);
            Assert.Equal(150, vp.ViewEnd, 9);
            Assert.Equal(50, vp.ViewStart, 9);
            vp.Pan(-10_000);
            Assert.Equal(0, vp.ViewStart, 9);

            // 限界幅より広いズームアウトは限界幅に丸まる
            vp.ZoomAt(0, 0.01);
            Assert.Equal(0, vp.ViewStart, 9);
            Assert.Equal(150, vp.ViewEnd, 9);
        }

        [Fact]
        public void FrameRange_AddsPadding_AndFrameContentUsesContentRange()
        {
            TimeViewport vp = Make(1000);
            vp.FrameRange(100, 200, 0.1);
            Assert.Equal(90, vp.ViewStart, 9);
            Assert.Equal(210, vp.ViewEnd, 9);

            Assert.False(vp.FrameContent());
            vp.SetContentRange(0, 1000);
            Assert.True(vp.FrameContent(0));
            Assert.Equal(0, vp.ViewStart, 9);
            Assert.Equal(1000, vp.ViewEnd, 9);
        }

        [Fact]
        public void EnsureVisible_PansMinimally()
        {
            TimeViewport vp = Make(1000, 0, 100);
            vp.EnsureVisible(50);
            Assert.Equal(0, vp.ViewStart, 9); // 既に見えている
            vp.EnsureVisible(150, 100); // 右へ 50 + 余白 10 tick
            Assert.Equal(160, vp.ViewEnd, 9);
            vp.EnsureVisible(-5);
            Assert.Equal(-5, vp.ViewStart, 9);
        }

        [Fact]
        public void Snap_Modes()
        {
            TimeViewport vp = Make();
            vp.SnapMode = TimeSnapMode.None;
            Assert.Equal(12.3, vp.Snap(12.3), 9);
            Assert.Equal(12, vp.SnapToLong(12.3)); // tick は整数なので None でも整数化
            vp.SnapMode = TimeSnapMode.Tick;
            Assert.Equal(13, vp.Snap(12.6), 9);
            vp.SnapMode = TimeSnapMode.Step;
            vp.SnapStepTicks = 10;
            Assert.Equal(10, vp.Snap(12.6), 9);
            Assert.Equal(20, vp.SnapToLong(15));
        }

        [Fact]
        public void Rate_Conversions()
        {
            var vp = new TimeViewport { Rate = TimeRate.Ntsc };
            Assert.Equal(24000.0 / 1001, vp.Rate.TicksPerSecond, 9);
            Assert.Equal(1.001, vp.TicksToSeconds(24), 9);
            Assert.Equal(24, vp.Rate.SecondsToTickRounded(1.001));
            vp.Rate = new TimeRate(0, 1); // 無効は無視
            Assert.Equal(TimeRate.Ntsc, vp.Rate);
        }

        [Theory]
        [InlineData(1000, 0, 100, 64, 10)]   // 10px/tick → 64px 以上の最小候補 = 10 tick
        [InlineData(1000, 0, 1000, 64, 100)] // 1px/tick → 100
        [InlineData(1000, 0, 10, 64, 1)]     // 100px/tick → 1
        [InlineData(1000, 0, 250, 64, 20)]   // 4px/tick → 16 tick 以上 = 20
        public void RulerStep_Frames_Chooses125Series(double width, double start, double end, double spacing, double expected)
        {
            TimeViewport vp = Make(width, start, end);
            Assert.Equal(expected, vp.ChooseMajorStepTicks(spacing), 9);
        }

        [Fact]
        public void RulerStep_Seconds_UsesTimeSeries()
        {
            // 30fps・1000px に 600 tick(20 秒) → 0.6 tick/px → 64px = 38.4 tick 以上 → 2 秒 = 60 tick
            TimeViewport vp = Make(1000, 0, 600);
            vp.DisplayMode = TimeDisplayMode.Seconds;
            Assert.Equal(60, vp.ChooseMajorStepTicks(64), 9);
            // 拡大して 5px/tick → 12.8 tick 以上 → 500ms = 15 tick
            vp.SetRange(0, 200);
            Assert.Equal(15, vp.ChooseMajorStepTicks(64), 9);
        }

        [Fact]
        public void RulerStep_Timecode_FrameStepsDoNotStraddleSecond()
        {
            TimeViewport vp = Make(1000, 0, 300); // 30fps, 0.3 tick/px → 19.2 tick 以上
            vp.DisplayMode = TimeDisplayMode.Timecode;
            // フレーム候補 1,2,5,10,20 のうち 20 は 5×… 系列の 30 未満チェックで残る → 20 は 1 秒(30)を跨がない
            Assert.Equal(20, vp.ChooseMajorStepTicks(64), 9);
            vp.SetRange(0, 600); // 38.4 tick 以上 → 2 秒 = 60
            Assert.Equal(60, vp.ChooseMajorStepTicks(64), 9);
        }

        [Fact]
        public void RulerTicks_MajorCoversView_MinorSubdivides()
        {
            TimeViewport vp = Make(1000, 0, 100); // step 10 → 10 本+端
            RulerTicks ticks = vp.ComputeRulerTicks(64, 6);
            Assert.Equal(10, ticks.MajorStepTicks);
            Assert.Equal(11, ticks.Major.Count); // 0..100
            Assert.Equal("0", ticks.Major[0].Label);
            Assert.Equal("100", ticks.Major[^1].Label);
            Assert.Equal(0, ticks.Major[0].X, 9);
            Assert.Equal(1000, ticks.Major[^1].X, 9);
            // 100px 間隔を 5 分割 = 20px ≥ 6 → 副目盛り 4 本 × 10 区間
            Assert.Equal(40, ticks.Minor.Count);
            Assert.All(ticks.Minor, m => Assert.Null(m.Label));
        }

        [Fact]
        public void RulerTicks_FramesStep1_HasNoMinor()
        {
            TimeViewport vp = Make(1000, 0, 10);
            RulerTicks ticks = vp.ComputeRulerTicks(64, 6);
            Assert.Equal(1, ticks.MajorStepTicks);
            Assert.Empty(ticks.Minor);
        }

        [Fact]
        public void RulerTicks_NegativeStart_IndexesFromFloor()
        {
            TimeViewport vp = Make(1000, -35, 65);
            RulerTicks ticks = vp.ComputeRulerTicks(64, 6);
            Assert.Equal(-30, ticks.Major[0].Tick, 9);
            Assert.Contains(ticks.Major, t => t.Tick == 0);
            Assert.Equal(60, ticks.Major[^1].Tick, 9);
        }

        [Fact]
        public void Format_Seconds_And_Timecode()
        {
            var vp = new TimeViewport { Rate = TimeRate.Fps30, DisplayMode = TimeDisplayMode.Seconds };
            Assert.Equal("0.5s", vp.FormatTick(15));
            Assert.Equal("2s", vp.FormatTick(60));
            vp.DisplayMode = TimeDisplayMode.Timecode;
            Assert.Equal("00:00:00", vp.FormatTick(0));
            Assert.Equal("00:01:15", vp.FormatTick(45));
            Assert.Equal("01:01:05", vp.FormatTick(61 * 30 + 5));
            Assert.Equal("01:00:00:00", vp.FormatTick(3600 * 30));
            Assert.Equal("-00:00:10", vp.FormatTick(-10));
        }

        [Fact]
        public void Changed_FiresOncePerBatch_AndNotForNoOp()
        {
            TimeViewport vp = Make(1000, 0, 100);
            int n = 0;
            vp.Changed += () => n++;
            vp.SetRange(0, 100); // 同値
            Assert.Equal(0, n);
            using (vp.BeginBatch())
            {
                vp.Pan(10);
                vp.ZoomAt(0, 2);
                vp.DisplayMode = TimeDisplayMode.Seconds;
                Assert.Equal(0, n);
            }
            Assert.Equal(1, n);
            vp.Pan(1);
            Assert.Equal(2, n);
        }
    }
}
