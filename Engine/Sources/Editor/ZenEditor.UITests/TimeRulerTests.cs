using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Xunit;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.UITests
{
    /// <summary>
    /// TimeRuler(時間軸ルーラ)をヘッドレス窓に載せ、幅の伝播・ホイールズーム・スクラブ(再生ヘッド)・
    /// テーマ既定値の適用を検証する。目盛りの選択規則そのものは Tests/TimeViewportTests 側。
    /// </summary>
    public sealed class TimeRulerTests
    {
        private static (Window Window, TimeRuler Ruler, TimeViewport Viewport) Mount(double width = 400)
        {
            var vp = new TimeViewport();
            vp.SetRange(0, 100);
            var ruler = new TimeRuler { Viewport = vp, Height = 24, VerticalAlignment = Avalonia.Layout.VerticalAlignment.Top };
            var window = new Window { Content = ruler, Width = width, Height = 60 };
            window.Show();
            window.UpdateLayout();
            return (window, ruler, vp);
        }

        [AvaloniaFact]
        public void DefaultTheme_AppliesBrushes_AndPropagatesWidth()
        {
            (_, TimeRuler ruler, TimeViewport vp) = Mount(400);
            Assert.NotNull(ruler.Background);   // ControlTheme が ZenControls* から引いた
            Assert.NotNull(ruler.TickBrush);
            Assert.NotNull(ruler.LabelBrush);
            Assert.NotNull(ruler.PlayheadBrush);
            Assert.Equal(400, vp.PixelWidth, 6); // レイアウト幅がビューポートへ流れる
            Assert.Equal(0, vp.ViewStart, 9);
            Assert.Equal(100, vp.ViewEnd, 9);
        }

        [AvaloniaFact]
        public void Wheel_ZoomsAroundCursor_ShiftPans()
        {
            (Window window, TimeRuler ruler, TimeViewport vp) = Mount(400);
            double pivot = vp.PixelToTick(100);
            window.MouseWheel(new Point(100, 12), new Vector(0, 1));
            Assert.True(vp.ViewLengthTicks < 100);
            Assert.Equal(pivot, vp.PixelToTick(100), 6);

            double before = vp.ViewStart;
            window.MouseWheel(new Point(100, 12), new Vector(0, -1), RawInputModifiers.Shift);
            Assert.True(vp.ViewStart > before); // Shift+下ホイール = 未来側へスクロール
            Assert.False(ruler.IsScrubbing);
        }

        [AvaloniaFact]
        public void LeftDrag_ScrubsPlayhead_WithSnapAndEvents()
        {
            (Window window, TimeRuler ruler, TimeViewport vp) = Mount(400); // 4px/tick
            var changes = new List<(long Old, long New)>();
            int started = 0, ended = 0;
            ruler.PlayheadChanged += (_, e) => changes.Add((e.OldTick, e.NewTick));
            ruler.ScrubStarted += (_, _) => started++;
            ruler.ScrubEnded += (_, _) => ended++;

            window.MouseDown(new Point(101, 12), MouseButton.Left);
            Assert.True(ruler.IsScrubbing);
            Assert.Contains(":scrubbing", ruler.Classes);
            Assert.Equal(25, ruler.Playhead); // 101px / 4 = 25.25 → 25

            window.MouseMove(new Point(203, 12));
            Assert.Equal(51, ruler.Playhead); // 50.75 → 51

            window.MouseUp(new Point(203, 12), MouseButton.Left);
            Assert.False(ruler.IsScrubbing);
            Assert.DoesNotContain(":scrubbing", ruler.Classes);
            Assert.Equal(1, started);
            Assert.Equal(1, ended);
            Assert.Equal(new[] { (0L, 25L), (25L, 51L) }, changes);
        }

        [AvaloniaFact]
        public void Scrub_ClampsToContentRange_AndProgrammaticSetDoesNotEcho()
        {
            (Window window, TimeRuler ruler, TimeViewport vp) = Mount(400);
            vp.SetContentRange(10, 40);
            int fired = 0;
            ruler.PlayheadChanged += (_, _) => fired++;

            ruler.Playhead = 99; // プログラム代入はイベントを出さない
            Assert.Equal(0, fired);

            window.MouseDown(new Point(0, 12), MouseButton.Left);
            Assert.Equal(10, ruler.Playhead);
            window.MouseMove(new Point(399, 12));
            Assert.Equal(40, ruler.Playhead);
            window.MouseUp(new Point(399, 12), MouseButton.Left);
            Assert.Equal(2, fired);
        }

        [AvaloniaFact]
        public void ScrubDisabled_LeftDragDoesNothing_MiddleDragPans()
        {
            (Window window, TimeRuler ruler, TimeViewport vp) = Mount(400);
            ruler.IsScrubEnabled = false;
            window.MouseDown(new Point(100, 12), MouseButton.Left);
            window.MouseUp(new Point(100, 12), MouseButton.Left);
            Assert.Equal(0, ruler.Playhead);

            window.MouseDown(new Point(200, 12), MouseButton.Middle);
            window.MouseMove(new Point(160, 12));
            window.MouseUp(new Point(160, 12), MouseButton.Middle);
            Assert.Equal(10, vp.ViewStart, 6); // 40px 左へ引いた = 10 tick 未来側
        }

        [AvaloniaFact]
        public void ViewportChange_Invalidates_AndSharedViewportSyncsTwoRulers()
        {
            var vp = new TimeViewport();
            vp.SetRange(0, 100);
            var a = new TimeRuler { Viewport = vp, Height = 24 };
            var b = new TimeRuler { Viewport = vp, Height = 24 };
            var panel = new StackPanel { Children = { a, b } };
            var window = new Window { Content = panel, Width = 400, Height = 100 };
            window.Show();
            window.UpdateLayout();

            window.MouseWheel(new Point(50, 12), new Vector(0, 1)); // a の上でズーム
            // b は同じビューポートを描くので、写像が一致する(状態は 1 つ)
            Assert.Equal(vp.PixelToTick(50), a.Viewport!.PixelToTick(50), 9);
            Assert.Same(a.Viewport, b.Viewport);
            Assert.True(vp.ViewLengthTicks < 100);
        }
    }
}
