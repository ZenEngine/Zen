using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.UITests
{
    /// <summary>
    /// CurveEditorView(描画 + 入力配線)をヘッドレス窓に載せ、サイズ伝播・テーマ・ポインタ → State の配線
    /// (キー移動・ハンドル・矩形選択・Esc 取消・Delete)・ホイールの軸ごとのズームを検証する。
    /// 編集ロジックそのものは Tests/CurveEditorStateTests 側。
    /// </summary>
    public sealed class CurveEditorViewTests
    {
        private static (Window Window, CurveEditorView View, CurveEditorState State, FloatCurve Curve) Mount()
        {
            var time = new TimeViewport();
            time.SetRange(0, 100);
            var state = new CurveEditorState(time);
            state.Values.SetRange(-10, 10);
            var curve = new FloatCurve(TimeRate.Fps30);
            state.AddTrack(curve, "A");
            var view = new CurveEditorView { State = state };
            var window = new Window { Content = view, Width = 1000, Height = 500 };
            window.Show();
            window.UpdateLayout();
            return (window, view, state, curve);
        }

        [AvaloniaFact]
        public void Theme_And_SizePropagation()
        {
            (_, CurveEditorView view, CurveEditorState s, _) = Mount();
            Assert.NotNull(view.Background);
            Assert.NotNull(view.KeyBrush);
            Assert.NotNull(view.CurvePalette);
            Assert.True(view.CurvePalette!.Count >= 4);
            Assert.Equal(1000, s.Time.PixelWidth, 6);
            Assert.Equal(500, s.Values.PixelHeight, 6);
            Assert.Equal(-10, s.Values.Min, 6); // 初回は範囲保持
        }

        [AvaloniaFact]
        public void Drag_MovesKey_Escape_Cancels()
        {
            (Window w, CurveEditorView view, CurveEditorState s, FloatCurve c) = Mount();
            uint a = c.AddKey(20, 0);
            w.MouseDown(new Point(200, 250), MouseButton.Left);
            Assert.Contains(":dragging", view.Classes);
            w.MouseMove(new Point(300, 250));
            c.TryGetKey(a, out CurveKey k);
            Assert.Equal(30, k.Tick);
            w.KeyPressQwerty(PhysicalKey.Escape, RawInputModifiers.None);
            c.TryGetKey(a, out k);
            Assert.Equal(20, k.Tick);
            Assert.DoesNotContain(":dragging", view.Classes);
            Assert.Equal(CurveGesture.None, s.Gesture);
            w.MouseUp(new Point(300, 250), MouseButton.Left); // 取消後の離しは無害
            Assert.Equal(20, c.Keys[0].Tick);
        }

        [AvaloniaFact]
        public void Drag_Commits_OnRelease_AndDeleteKeyRemoves()
        {
            (Window w, _, CurveEditorState s, FloatCurve c) = Mount();
            uint a = c.AddKey(20, 0);
            int ended = 0;
            s.EditEnded += _ => ended++;
            w.MouseDown(new Point(200, 250), MouseButton.Left);
            w.MouseMove(new Point(400, 125));
            w.MouseUp(new Point(400, 125), MouseButton.Left);
            c.TryGetKey(a, out CurveKey k);
            Assert.Equal(40, k.Tick);
            Assert.Equal(5, k.Value, 3);
            Assert.Equal(1, ended);
            Assert.True(s.IsSelected(new KeyRef(0, a)));

            w.KeyPressQwerty(PhysicalKey.Delete, RawInputModifiers.None);
            Assert.Empty(c.Keys);
        }

        [AvaloniaFact]
        public void BoxSelect_ByDrag_OnEmptyArea()
        {
            (Window w, _, CurveEditorState s, FloatCurve c) = Mount();
            c.AddKey(10, 0);
            c.AddKey(20, 5);
            c.AddKey(80, -5);
            w.MouseDown(new Point(50, 50), MouseButton.Left);
            w.MouseMove(new Point(250, 300));
            Assert.NotNull(s.SelectionBox);
            w.MouseUp(new Point(250, 300), MouseButton.Left);
            Assert.Equal(2, s.Selection.Count);
        }

        [AvaloniaFact]
        public void Wheel_ZoomsBothAxes_CtrlTimeOnly_AltValueOnly()
        {
            (Window w, _, CurveEditorState s, _) = Mount();
            w.MouseWheel(new Point(500, 250), new Vector(0, 1));
            Assert.True(s.Time.ViewLengthTicks < 100);
            Assert.True(s.Values.Range < 20);

            double t = s.Time.ViewLengthTicks, v = s.Values.Range;
            w.MouseWheel(new Point(500, 250), new Vector(0, 1), RawInputModifiers.Control);
            Assert.True(s.Time.ViewLengthTicks < t);
            Assert.Equal(v, s.Values.Range, 9);

            t = s.Time.ViewLengthTicks;
            w.MouseWheel(new Point(500, 250), new Vector(0, 1), RawInputModifiers.Alt);
            Assert.Equal(t, s.Time.ViewLengthTicks, 9);
            Assert.True(s.Values.Range < v);
        }

        [AvaloniaFact]
        public void MiddleDrag_PansBothAxes()
        {
            (Window w, _, CurveEditorState s, _) = Mount();
            w.MouseDown(new Point(500, 250), MouseButton.Middle);
            w.MouseMove(new Point(400, 200));
            w.MouseUp(new Point(400, 200), MouseButton.Middle);
            Assert.Equal(10, s.Time.ViewStart, 6);   // 内容を 100px 左へ引いた = 範囲は 10 tick 未来側
            Assert.Equal(-12, s.Values.Min, 6);       // 内容を 50px 上へ引いた = 範囲は値 2 だけ小さい側
        }

        private static List<string?> Headers(ContextMenu menu)
        {
            var list = new List<string?>();
            foreach (object o in menu.ItemsSource!) { list.Add((o as MenuItem)?.Header?.ToString()); }
            return list;
        }

        private static MenuItem Item(ContextMenu menu, string header) =>
            menu.ItemsSource!.Cast<object>().OfType<MenuItem>().First(m => (string?)m.Header == header);

        [AvaloniaFact]
        public void ContextMenu_OffersAddDeleteInterpolation_ByHit()
        {
            (_, CurveEditorView view, CurveEditorState s, FloatCurve c) = Mount();
            uint a = c.AddKey(20, 0);
            c.AddKey(60, 5);

            // 空白: トラック 1 本なので "Add Key Here" が直接出る。Delete は選択が無いので出ない。
            ContextMenu empty = view.CreateContextMenu(500, 400);
            Assert.Contains("Add Key Here", Headers(empty));
            Assert.DoesNotContain("Delete Key", Headers(empty));
            Item(empty, "Add Key Here").Command!.Execute(null);
            Assert.Equal(3, c.Keys.Count);
            Assert.True(s.HasSelection);

            // キーの上: 未選択なら選択され、Delete / Interpolation / Tangents が出る
            s.ClearSelection();
            ContextMenu onKey = view.CreateContextMenu(200, 250);
            Assert.True(s.IsSelected(new KeyRef(0, a)));
            Assert.Contains("Delete Key", Headers(onKey));
            Assert.Contains("Interpolation", Headers(onKey));
            Assert.Contains("Tangents", Headers(onKey));
            Item(onKey, "Delete Key").Command!.Execute(null);
            Assert.Equal(-1, c.IndexOf(a));

            // カーブ線の上: そのカーブへ追加
            ContextMenu onCurve = view.CreateContextMenu(400, s.Values.ValueToPixel(c.Evaluate(40)));
            Assert.Contains(Headers(onCurve), h => h != null && h.StartsWith("Add Key on"));
        }

        [AvaloniaFact]
        public void RightDrag_PansBothAxes_WithoutMenu()
        {
            (Window w, _, CurveEditorState s, _) = Mount();
            w.MouseDown(new Point(500, 250), MouseButton.Right);
            w.MouseMove(new Point(400, 200));
            w.MouseUp(new Point(400, 200), MouseButton.Right);
            Assert.Equal(10, s.Time.ViewStart, 6);
            Assert.Equal(-12, s.Values.Min, 6);
        }

        [AvaloniaFact]
        public void RulerRightDrag_Pans()
        {
            var time = new TimeViewport();
            time.SetRange(0, 100);
            var ruler = new TimeRuler { Viewport = time, Height = 24, VerticalAlignment = Avalonia.Layout.VerticalAlignment.Top };
            var window = new Window { Content = ruler, Width = 400, Height = 60 };
            window.Show();
            window.UpdateLayout();
            window.MouseDown(new Point(200, 12), MouseButton.Right);
            window.MouseMove(new Point(160, 12));
            window.MouseUp(new Point(160, 12), MouseButton.Right);
            Assert.Equal(10, time.ViewStart, 6);
            Assert.Equal(0, ruler.Playhead);
        }

        [AvaloniaFact]
        public void Hover_TracksKeyUnderPointer_AndClearsOnExit()
        {
            (Window w, CurveEditorView view, _, FloatCurve c) = Mount();
            uint a = c.AddKey(20, 0);
            w.MouseMove(new Point(202, 251));
            Assert.Equal(new KeyRef(0, a), view.HoverKey);
            w.MouseMove(new Point(600, 400));
            Assert.Null(view.HoverKey);
        }

        [AvaloniaFact]
        public void Hotkeys_CopyPaste_Insert_Interpolation_Nudge_Normalize_EscClears()
        {
            (Window w, CurveEditorView view, CurveEditorState s, FloatCurve c) = Mount();
            uint a = c.AddKey(20, 0);
            c.AddKey(60, 5);
            view.Playhead = 40;
            view.Focus();
            s.Select(new KeyRef(0, a));

            w.KeyPressQwerty(PhysicalKey.C, RawInputModifiers.Control);
            Assert.NotNull(CurveEditorView.Clipboard);
            w.KeyPressQwerty(PhysicalKey.V, RawInputModifiers.Control); // 再生ヘッド(40)へ
            Assert.Equal(new long[] { 20, 40, 60 }, c.Keys.Select(k => k.Tick));
            Assert.True(s.IsSelected(new KeyRef(0, c.Keys[1].Id)));

            w.KeyPressQwerty(PhysicalKey.Digit2, RawInputModifiers.None); // Linear
            Assert.Equal(CurveInterpolation.Linear, c.Keys[1].Interpolation);

            w.KeyPressQwerty(PhysicalKey.ArrowRight, RawInputModifiers.Shift); // +10 tick
            Assert.Equal(50, c.Keys[1].Tick);
            w.KeyPressQwerty(PhysicalKey.ArrowUp, RawInputModifiers.None); // 値軸グリッド 1 目盛り(2)
            Assert.Equal(2, c.Keys[1].Value, 4);

            view.Playhead = 80;
            w.KeyPressQwerty(PhysicalKey.Insert, RawInputModifiers.None); // 選択カーブへ 80 でキー
            Assert.Contains(c.Keys, k => k.Tick == 80);

            w.KeyPressQwerty(PhysicalKey.N, RawInputModifiers.None);
            Assert.True(s.IsNormalized);
            w.KeyPressQwerty(PhysicalKey.N, RawInputModifiers.None);
            Assert.False(s.IsNormalized);

            w.KeyPressQwerty(PhysicalKey.Escape, RawInputModifiers.None); // ジェスチャ無し → 選択解除
            Assert.False(s.HasSelection);
            CurveEditorView.Clipboard = null;
        }

        [AvaloniaFact]
        public void NoPlayhead_InsertAndPaste_UsePointerTime_AndNoPlayheadSnap()
        {
            (Window w, CurveEditorView view, CurveEditorState s, FloatCurve c) = Mount();
            view.Playhead = 40;
            view.IsPlayheadVisible = false;
            Assert.Null(s.PlayheadTick); // 吸着/Retime の基点にしない
            uint a = c.AddKey(20, 0);
            c.AddKey(90, 5);
            view.Focus();
            s.Select(new KeyRef(0, a));

            w.KeyPressQwerty(PhysicalKey.C, RawInputModifiers.Control);
            w.MouseMove(new Point(600, 400)); // 1000px/100tick → 60
            w.KeyPressQwerty(PhysicalKey.V, RawInputModifiers.Control);
            Assert.Equal(new long[] { 20, 60, 90 }, c.Keys.Select(k => k.Tick));

            w.MouseMove(new Point(700, 400));
            w.KeyPressQwerty(PhysicalKey.Insert, RawInputModifiers.None); // 選択カーブへ 70 でキー
            Assert.Contains(c.Keys, k => k.Tick == 70);
            Assert.DoesNotContain(c.Keys, k => k.Tick == 40); // 隠れた再生ヘッドは使わない

            view.IsPlayheadVisible = true;
            Assert.Equal(40, s.PlayheadTick);
            CurveEditorView.Clipboard = null;
        }

        [AvaloniaFact]
        public void SharedTimeViewport_WithRuler_StaysInSync()
        {
            var time = new TimeViewport();
            time.SetRange(0, 100);
            var state = new CurveEditorState(time);
            var ruler = new TimeRuler { Viewport = time, Height = 24 };
            var view = new CurveEditorView { State = state, Height = 300 };
            var panel = new StackPanel { Children = { ruler, view } };
            var window = new Window { Content = panel, Width = 800, Height = 400 };
            window.Show();
            window.UpdateLayout();

            window.MouseWheel(new Point(100, 100), new Vector(0, 1), RawInputModifiers.Control); // ビューの上で時間ズーム
            Assert.True(time.ViewLengthTicks < 100);
            Assert.Same(time, ruler.Viewport);
            Assert.Equal(800, time.PixelWidth, 6);
        }
    }
}
