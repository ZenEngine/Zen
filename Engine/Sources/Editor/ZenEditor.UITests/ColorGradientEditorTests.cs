using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Avalonia.Media;
using Xunit;
using ZenEditor.Controls;

namespace ZenEditor.UITests
{
    /// <summary>
    /// ColorGradient(モデル)と ColorGradientRamp / ColorGradientEditor(UI)のテスト。
    /// モデル: 位置昇順の維持・線形/ステップ評価・最後の 1 本は消えない・Snapshot/Restore。
    /// UI: つまみ列の空きクリックで追加+ドラッグ移動、Delete で削除、選択と下段の欄の同期、ランプのブラシ生成。
    /// </summary>
    public sealed class ColorGradientEditorTests
    {
        // ---------- モデル ----------

        [Fact]
        public void Evaluate_Linear_InterpolatesInLinearRgb_AndAlphaIndependently()
        {
            var g = new ColorGradient(new RgbaF(0f, 0f, 0f, 0f), new RgbaF(1f, 1f, 1f, 1f));
            g.AddAlphaStop(0.5f, 1f); // 不透明度は 0.5 で既に 1(色は 0.5 でまだ灰)

            RgbaF mid = g.Evaluate(0.5f);
            Assert.Equal(0.5f, mid.R, 4);
            Assert.Equal(0.5f, mid.G, 4);
            Assert.Equal(0.5f, mid.B, 4);
            Assert.Equal(1f, mid.A, 4);
            Assert.Equal(0.5f, g.EvaluateAlpha(0.25f), 4);
            // 範囲外はクランプ
            Assert.Equal(RgbaF.Black with { A = 0f }, g.Evaluate(-1f));
            Assert.Equal(RgbaF.White, g.Evaluate(2f));
        }

        [Fact]
        public void Evaluate_Constant_HoldsPreviousStop()
        {
            var g = new ColorGradient(new RgbaF(1f, 0f, 0f, 1f), new RgbaF(0f, 0f, 1f, 1f)) { Interpolation = GradientInterpolation.Constant };
            g.AddColorStop(0.5f, new RgbaF(0f, 1f, 0f, 1f));

            Assert.Equal(1f, g.EvaluateRgb(0.49f).R);
            Assert.Equal(1f, g.EvaluateRgb(0.5f).G);
            Assert.Equal(1f, g.EvaluateRgb(0.99f).G);
            Assert.Equal(1f, g.EvaluateRgb(1f).B);
        }

        [Fact]
        public void AddAndMove_KeepStopsSortedAndIdStable()
        {
            var g = new ColorGradient();
            uint a = g.AddColorStop(0.8f, new RgbaF(1f, 0f, 0f, 1f));
            uint b = g.AddColorStop(0.2f, new RgbaF(0f, 1f, 0f, 1f));
            Assert.Equal(new[] { 0f, 0.2f, 0.8f }, g.ColorStops.Select(s => s.Position));

            g.MoveStop(new GradientStopRef(GradientTrack.Color, b), 0.9f);
            Assert.Equal(new[] { 0f, 0.8f, 0.9f }, g.ColorStops.Select(s => s.Position));
            Assert.True(g.TryGetColorStop(b, out ColorGradientStop moved));
            Assert.Equal(0f, moved.Color.R);
            Assert.Equal(2, g.IndexOfColorStop(b));
            Assert.Equal(1, g.IndexOfColorStop(a));
        }

        [Fact]
        public void AddStopAt_UsesEvaluatedValue_SoLookDoesNotChange()
        {
            var g = new ColorGradient(new RgbaF(0f, 0f, 0f, 0f), new RgbaF(1f, 1f, 1f, 1f));
            RgbaF before = g.Evaluate(0.3f);
            g.AddStopAt(GradientTrack.Color, 0.6f);
            g.AddStopAt(GradientTrack.Alpha, 0.6f);
            Assert.Equal(before.R, g.Evaluate(0.3f).R, 5);
            Assert.Equal(before.A, g.Evaluate(0.3f).A, 5);
            Assert.Equal(0.6f, g.Evaluate(0.6f).R, 5);
        }

        [Fact]
        public void RemoveStop_RefusesLastOne_AndRaisesChanged()
        {
            var g = new ColorGradient();
            int changed = 0;
            g.Changed += _ => changed++;
            uint id = g.AddColorStop(0.5f, RgbaF.Black);
            Assert.True(g.RemoveStop(new GradientStopRef(GradientTrack.Color, id)));
            Assert.False(g.RemoveStop(new GradientStopRef(GradientTrack.Color, g.ColorStops[0].Id)));
            Assert.False(g.RemoveStop(new GradientStopRef(GradientTrack.Alpha, g.AlphaStops[0].Id)));
            Assert.Equal(2, changed);
        }

        [Fact]
        public void SnapshotRestore_RoundTrips_AndReassignsIds()
        {
            var g = new ColorGradient(new RgbaF(1f, 0f, 0f, 0.25f), new RgbaF(0f, 0f, 1f, 1f)) { Interpolation = GradientInterpolation.Constant };
            uint mid = g.AddColorStop(0.5f, new RgbaF(0f, 1f, 0f, 1f));
            ColorGradientData snap = g.Snapshot();

            g.SetColor(mid, RgbaF.White);
            g.Interpolation = GradientInterpolation.Linear;
            g.Restore(snap);

            Assert.Equal(GradientInterpolation.Constant, g.Interpolation);
            Assert.Equal(3, g.ColorStops.Count);
            Assert.Equal(1f, g.ColorStops[1].Color.G);
            Assert.Equal(0.25f, g.AlphaStops[0].Alpha);
            Assert.False(g.TryGetColorStop(mid, out _)); // Id は振り直し
        }

        // ---------- ランプ ----------

        private static (Window Window, ColorGradientRamp Ramp, ColorGradient Gradient) MountRamp()
        {
            var g = new ColorGradient(new RgbaF(0f, 0f, 0f, 1f), new RgbaF(1f, 1f, 1f, 1f));
            var ramp = new ColorGradientRamp { Gradient = g, Width = 410, Height = 46 };
            var window = new Window { Content = ramp, Width = 410, Height = 46 };
            window.Show();
            return (window, ramp, g);
        }

        [AvaloniaFact]
        public void ClickEmptyHandleRow_AddsStopAtPointer_AndDragMovesIt()
        {
            (Window w, ColorGradientRamp ramp, ColorGradient g) = MountRamp();
            Rect band = ramp.BandRect;
            int started = 0, ended = 0;
            ramp.EditStarted += () => started++;
            ramp.EditEnded += () => ended++;

            // 色つまみ列(帯の下)の位置 0.5 をクリック → 追加+選択。
            double y = band.Bottom + ColorGradientRamp.HandleRowHeight / 2;
            w.MouseDown(new Point(ramp.PositionToX(0.5f), y), MouseButton.Left);
            Assert.Equal(3, g.ColorStops.Count);
            Assert.NotNull(ramp.SelectedStop);
            Assert.Equal(GradientTrack.Color, ramp.SelectedStop!.Value.Track);
            Assert.Equal(0.5f, g.PositionOf(ramp.SelectedStop.Value)!.Value, 2);
            Assert.Equal(0.5f, g.ColorStops[1].Color.R, 2); // 評価値で追加 = 見た目は変わらない

            w.MouseMove(new Point(ramp.PositionToX(0.75f), y));
            Assert.Equal(0.75f, g.PositionOf(ramp.SelectedStop.Value)!.Value, 2);
            w.MouseUp(new Point(ramp.PositionToX(0.75f), y), MouseButton.Left);
            Assert.Equal(1, started);
            Assert.Equal(1, ended);
        }

        [AvaloniaFact]
        public void ClickAlphaRow_AddsAlphaStop_AndDeleteKeyRemovesIt()
        {
            (Window w, ColorGradientRamp ramp, ColorGradient g) = MountRamp();
            Rect band = ramp.BandRect;
            double y = band.Y - ColorGradientRamp.HandleRowHeight / 2;
            w.MouseDown(new Point(ramp.PositionToX(0.25f), y), MouseButton.Left);
            w.MouseUp(new Point(ramp.PositionToX(0.25f), y), MouseButton.Left);
            Assert.Equal(3, g.AlphaStops.Count);
            Assert.Equal(GradientTrack.Alpha, ramp.SelectedStop!.Value.Track);

            w.KeyPressQwerty(PhysicalKey.Delete, RawInputModifiers.None);
            Assert.Equal(2, g.AlphaStops.Count);
            // 隣(位置 0 の方が近い)を選び直す
            Assert.Equal(0f, g.PositionOf(ramp.SelectedStop!.Value));
        }

        [AvaloniaFact]
        public void ClickExistingHandle_SelectsWithoutAdding()
        {
            (Window w, ColorGradientRamp ramp, ColorGradient g) = MountRamp();
            Rect band = ramp.BandRect;
            double y = band.Bottom + ColorGradientRamp.HandleRowHeight / 2;
            w.MouseDown(new Point(ramp.PositionToX(1f), y), MouseButton.Left);
            w.MouseUp(new Point(ramp.PositionToX(1f), y), MouseButton.Left);
            Assert.Equal(2, g.ColorStops.Count);
            Assert.Equal(g.ColorStops[1].Id, ramp.SelectedStop!.Value.Id);
        }

        [AvaloniaFact]
        public void ShowAlphaFalse_IgnoresAlphaRow()
        {
            (Window w, ColorGradientRamp ramp, ColorGradient g) = MountRamp();
            ramp.ShowAlpha = false;
            w.MouseDown(new Point(ramp.PositionToX(0.5f), 2), MouseButton.Left);
            w.MouseUp(new Point(ramp.PositionToX(0.5f), 2), MouseButton.Left);
            Assert.Equal(2, g.AlphaStops.Count);
            Assert.Null(ramp.SelectedStop);
        }

        /// <summary>LinearGradientBrush は AvaloniaObject なので UI スレッド上で([AvaloniaFact])作る。</summary>
        [AvaloniaFact]
        public void BandBrush_Constant_EmitsHardEdges_AndLinearSubdivides()
        {
            var g = new ColorGradient(new RgbaF(1f, 0f, 0f, 1f), new RgbaF(0f, 0f, 1f, 1f));
            g.AddColorStop(0.5f, new RgbaF(0f, 1f, 0f, 1f));

            LinearGradientBrush linear = ColorGradientRamp.BuildBandBrush(g, withAlpha: false, srgb: true);
            Assert.True(linear.GradientStops.Count > 8);
            Assert.Equal(0, linear.GradientStops[0].Offset);
            Assert.Equal(1, linear.GradientStops[^1].Offset);

            g.Interpolation = GradientInterpolation.Constant;
            LinearGradientBrush step = ColorGradientRamp.BuildBandBrush(g, withAlpha: false, srgb: true);
            // 0 / (0.5, 0.5) / (1, 1) = 5 点。0.5 の左は赤、右は緑。
            Assert.Equal(5, step.GradientStops.Count);
            Assert.Equal(0.5, step.GradientStops[1].Offset);
            Assert.Equal(0.5, step.GradientStops[2].Offset);
            Assert.Equal(255, step.GradientStops[1].Color.R);
            Assert.Equal(255, step.GradientStops[2].Color.G);
        }

        // ---------- 複合編集子 ----------

        [AvaloniaFact]
        public void Editor_SelectionSyncsFields_AndFieldEditsWriteBack()
        {
            var g = new ColorGradient(new RgbaF(1f, 0f, 0f, 0.5f), new RgbaF(0f, 0f, 1f, 1f));
            var editor = new ColorGradientEditor { Gradient = g, Width = 400 };
            var window = new Window { Content = editor, Width = 400, Height = 100 };
            window.Show();

            Assert.Contains(":empty", editor.Classes);
            editor.SelectedStop = new GradientStopRef(GradientTrack.Color, g.ColorStops[1].Id);
            Assert.Contains(":color", editor.Classes);
            Assert.Equal(1.0, editor.StopPosition);
            Assert.Equal(1f, editor.StopColor.B);

            editor.StopPosition = 0.7;
            Assert.Equal(0.7f, g.ColorStops[1].Position, 4);
            editor.StopColor = new RgbaF(0f, 1f, 0f, 1f);
            Assert.Equal(1f, g.ColorStops[1].Color.G);

            editor.SelectedStop = new GradientStopRef(GradientTrack.Alpha, g.AlphaStops[0].Id);
            Assert.Contains(":alpha", editor.Classes);
            Assert.Equal(0.5, editor.StopAlpha, 4);
            editor.StopAlpha = 0.25;
            Assert.Equal(0.25f, g.AlphaStops[0].Alpha, 4);

            editor.InterpolationIndex = 1;
            Assert.Equal(GradientInterpolation.Constant, g.Interpolation);

            // 外からのモデル変更 → 欄へ反映
            g.MoveStop(editor.SelectedStop.Value, 0.4f);
            Assert.Equal(0.4, editor.StopPosition, 4);
        }

        [AvaloniaFact]
        public void Editor_RampSelectionFlowsUp_AndDeleteButtonRemoves()
        {
            var g = new ColorGradient(new RgbaF(0f, 0f, 0f, 1f), new RgbaF(1f, 1f, 1f, 1f));
            var editor = new ColorGradientEditor { Gradient = g, Width = 400 };
            var window = new Window { Content = editor, Width = 400, Height = 100 };
            window.Show();
            ColorGradientRamp ramp = editor.Ramp!;

            Point origin = ramp.TranslatePoint(new Point(0, 0), window)!.Value;
            double y = origin.Y + ramp.BandRect.Bottom + ColorGradientRamp.HandleRowHeight / 2;
            double x = origin.X + ramp.PositionToX(0.5f);
            window.MouseDown(new Point(x, y), MouseButton.Left);
            window.MouseUp(new Point(x, y), MouseButton.Left);

            Assert.Equal(3, g.ColorStops.Count);
            Assert.NotNull(editor.SelectedStop);
            Assert.Equal(editor.SelectedStop, ramp.SelectedStop);
            Assert.True(editor.CanDeleteStop);

            Assert.True(ramp.DeleteStop(editor.SelectedStop!.Value));
            Assert.Equal(2, g.ColorStops.Count);
        }
    }
}
