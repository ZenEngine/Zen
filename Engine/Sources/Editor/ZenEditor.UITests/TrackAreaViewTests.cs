using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Xunit;
using ZenEditor.Controls.Timeline;
using ZenEditor.Controls.Tracks;

namespace ZenEditor.UITests
{
    /// <summary>
    /// TrackAreaView / TrackHeaderView / TransportBar をヘッドレス窓に載せ、テーマ・サイズ伝播・ポインタ → State の配線
    /// (キー移動・Esc・ホイール・見出しの展開/選択/トグル)・コンテキストメニュー・再生バーのボタンを検証する。
    /// 編集ロジックそのものは Tests/TrackAreaStateTests 側。
    /// </summary>
    public sealed class TrackAreaViewTests
    {
        private static (Window Window, TrackAreaView View, TrackAreaState State, EventKeyChannel Keys, TrackRow Parent) Mount()
        {
            var time = new TimeViewport();
            time.SetRange(0, 100);
            var state = new TrackAreaState(time);
            var keys = new EventKeyChannel();
            keys.AddKey(20);
            keys.AddKey(60);
            var sections = new SectionChannel();
            sections.AddSection(10, 40, "S");
            var parent = new TrackRow("Parent");
            parent.Children.Add(new TrackRow("Keys", keys: keys));
            parent.Children.Add(new TrackRow("Sections", sections: sections));
            state.Rows.Add(parent);
            for (int i = 0; i < 20; i++) { state.Rows.Add(new TrackRow($"Row {i}", keys: new EventKeyChannel())); }
            var view = new TrackAreaView { State = state };
            var window = new Window { Content = view, Width = 1000, Height = 240 };
            window.Show();
            window.UpdateLayout();
            return (window, view, state, keys, parent);
        }

        // 行: 0 Parent(y12) / 1 Keys(y36) / 2 Sections(y60) / 3.. Row i

        [AvaloniaFact]
        public void Theme_And_SizePropagation()
        {
            (_, TrackAreaView view, TrackAreaState s, _, _) = Mount();
            Assert.NotNull(view.Background);
            Assert.NotNull(view.KeyBrush);
            Assert.NotNull(view.RowAltBrush);
            Assert.NotNull(view.Palette);
            Assert.Equal(1000, s.Time.PixelWidth, 6);
            Assert.Equal(240, s.PixelHeight, 6);
            Assert.Equal(23 * 24, s.ContentHeight);
        }

        [AvaloniaFact]
        public void Drag_MovesKey_Escape_Cancels_Delete_Removes()
        {
            (Window w, TrackAreaView view, TrackAreaState s, EventKeyChannel keys, _) = Mount();
            uint a = keys.Keys[0].Id;
            w.MouseDown(new Point(200, 36), MouseButton.Left);
            Assert.Contains(":dragging", view.Classes);
            w.MouseMove(new Point(300, 36));
            keys.TryGetKey(a, out TrackKey k);
            Assert.Equal(30, k.Tick);
            w.KeyPressQwerty(PhysicalKey.Escape, RawInputModifiers.None);
            keys.TryGetKey(a, out k);
            Assert.Equal(20, k.Tick);
            Assert.DoesNotContain(":dragging", view.Classes);
            w.MouseUp(new Point(300, 36), MouseButton.Left);

            w.MouseDown(new Point(200, 36), MouseButton.Left);
            w.MouseMove(new Point(350, 36));
            w.MouseUp(new Point(350, 36), MouseButton.Left);
            keys.TryGetKey(a, out k);
            Assert.Equal(35, k.Tick);
            Assert.True(s.HasSelection);
            w.KeyPressQwerty(PhysicalKey.Delete, RawInputModifiers.None);
            Assert.Single(keys.Keys);
        }

        [AvaloniaFact]
        public void Wheel_ScrollsRows_CtrlZoomsTime_ShiftPansTime()
        {
            (Window w, _, TrackAreaState s, _, _) = Mount();
            w.MouseWheel(new Point(500, 100), new Vector(0, -1));
            Assert.Equal(48, s.VerticalOffset, 6);
            Assert.Equal(100, s.Time.ViewLengthTicks, 6);
            w.MouseWheel(new Point(500, 100), new Vector(0, 1), RawInputModifiers.Control);
            Assert.True(s.Time.ViewLengthTicks < 100);
            Assert.Equal(48, s.VerticalOffset, 6);
            double start = s.Time.ViewStart;
            w.MouseWheel(new Point(500, 100), new Vector(0, -1), RawInputModifiers.Shift);
            Assert.True(s.Time.ViewStart > start);
        }

        [AvaloniaFact]
        public void DoubleClick_OnRow_AddsKeyOrSection_AndSectionEdgeCursor()
        {
            (Window w, TrackAreaView view, TrackAreaState s, EventKeyChannel keys, _) = Mount();
            // 同じ点で連続 2 回押す = ダブルクリック(ClickCount は入力層が数える)
            w.MouseDown(new Point(800, 36), MouseButton.Left);
            w.MouseUp(new Point(800, 36), MouseButton.Left);
            w.MouseDown(new Point(800, 36), MouseButton.Left);
            w.MouseUp(new Point(800, 36), MouseButton.Left);
            Assert.Contains(keys.Keys, k => k.Tick == 80);
            Assert.True(s.HasSelection);

            w.MouseMove(new Point(400, 60)); // S の終端(40)
            Assert.Equal(TrackHitKind.SectionEnd, view.Hover.Kind);
            Assert.NotNull(view.Cursor);
        }

        private static List<string?> Headers(ContextMenu menu)
        {
            var list = new List<string?>();
            foreach (object o in menu.ItemsSource!) { list.Add((o as MenuItem)?.Header?.ToString()); }
            return list;
        }

        [AvaloniaFact]
        public void ContextMenu_BySectionOrRow()
        {
            (_, TrackAreaView view, TrackAreaState s, _, _) = Mount();
            view.Playhead = 25;
            ContextMenu onSection = view.CreateContextMenu(250, 60);
            Assert.True(s.HasSelection);
            Assert.Contains("Delete", Headers(onSection));
            Assert.Contains("Split at Playhead", Headers(onSection));
            ContextMenu onKeyRow = view.CreateContextMenu(900, 36);
            Assert.Contains("Add Key Here", Headers(onKeyRow));
            Assert.DoesNotContain("Add Section Here", Headers(onKeyRow));
            ContextMenu onSectionRow = view.CreateContextMenu(900, 60);
            Assert.Contains("Add Section Here", Headers(onSectionRow));
        }

        [AvaloniaFact]
        public void Header_ExpanderCollapses_ClickSelectsRow_TogglesMuteLock()
        {
            var time = new TimeViewport();
            time.SetRange(0, 100);
            var state = new TrackAreaState(time);
            var parent = new TrackRow("Parent");
            parent.Children.Add(new TrackRow("Child", keys: new EventKeyChannel()));
            state.Rows.Add(parent);
            var header = new TrackHeaderView { State = state, Width = 200, VerticalAlignment = Avalonia.Layout.VerticalAlignment.Top, Height = 100 };
            var window = new Window { Content = header, Width = 200, Height = 100 };
            window.Show();
            window.UpdateLayout();
            Assert.NotNull(header.Foreground);
            Assert.Equal(2, state.VisibleRows.Count);

            window.MouseDown(new Point(10, 12), MouseButton.Left);
            window.MouseUp(new Point(10, 12), MouseButton.Left);
            Assert.False(parent.IsExpanded);
            Assert.Single(state.VisibleRows);

            window.MouseDown(new Point(80, 12), MouseButton.Left);
            window.MouseUp(new Point(80, 12), MouseButton.Left);
            Assert.True(state.IsRowSelected(parent));

            int activated = 0;
            header.RowActivated += (_, _) => activated++;
            window.MouseDown(new Point(80, 12), MouseButton.Left);
            window.MouseUp(new Point(80, 12), MouseButton.Left);
            Assert.Equal(1, activated);

            window.MouseDown(new Point(200 - 8, 12), MouseButton.Left); // L
            window.MouseUp(new Point(200 - 8, 12), MouseButton.Left);
            Assert.True(parent.IsLocked);
            window.MouseDown(new Point(200 - 16 - 10, 12), MouseButton.Left); // M
            window.MouseUp(new Point(200 - 16 - 10, 12), MouseButton.Left);
            Assert.True(parent.IsMuted);
        }

        [AvaloniaFact]
        public void Ruler_RangeBracketDrag_ChangesContentRange_AndRaisesEvent()
        {
            var time = new TimeViewport();
            time.SetRange(0, 100);
            time.SetContentRange(0, 80);
            var ruler = new TimeRuler { Viewport = time, Height = 24, VerticalAlignment = Avalonia.Layout.VerticalAlignment.Top };
            var window = new Window { Content = ruler, Width = 1000, Height = 60 };
            window.Show();
            window.UpdateLayout();
            int changed = 0;
            ruler.ContentRangeChanged += (_, _) => changed++;
            // 終了の括弧(x=800)を 600 へ
            window.MouseDown(new Point(800, 12), MouseButton.Left);
            Assert.True(ruler.IsDraggingRange);
            window.MouseMove(new Point(600, 12));
            Assert.Equal(60, time.ContentEnd);
            window.MouseUp(new Point(600, 12), MouseButton.Left);
            Assert.Equal(1, changed);
            Assert.Equal(0, ruler.Playhead); // スクラブにはならない
            // 開始の括弧は終了を越えない
            window.MouseDown(new Point(0, 12), MouseButton.Left);
            window.MouseMove(new Point(900, 12));
            Assert.Equal(59, time.ContentStart);
            window.MouseUp(new Point(900, 12), MouseButton.Left);
        }

        [AvaloniaFact]
        public void Header_DragRow_RaisesMoveRequest_AmongSiblings()
        {
            var time = new TimeViewport();
            time.SetRange(0, 100);
            var state = new TrackAreaState(time);
            var a = new TrackRow("A");
            a.Children.Add(new TrackRow("A1", keys: new EventKeyChannel()));
            var b = new TrackRow("B");
            var c = new TrackRow("C");
            state.Rows.Add(a); state.Rows.Add(b); state.Rows.Add(c);
            var header = new TrackHeaderView { State = state, Width = 200, VerticalAlignment = Avalonia.Layout.VerticalAlignment.Top, Height = 200 };
            var window = new Window { Content = header, Width = 200, Height = 200 };
            window.Show();
            window.UpdateLayout();
            var moves = new List<(string Row, int Index)>();
            header.RowMoveRequested += (_, e) => moves.Add((e.Row.Name, e.NewIndex));
            // 行: A(0..24) A1(24..48) B(48..72) C(72..96)。A を C の下へ。
            window.MouseDown(new Point(80, 12), MouseButton.Left);
            window.MouseMove(new Point(80, 94));
            Assert.True(header.IsDraggingRow);
            window.MouseUp(new Point(80, 94), MouseButton.Left);
            Assert.Equal(new[] { ("A", 2) }, moves);
            // 動かさずに離す = 並べ替えなし、選択だけ
            window.MouseDown(new Point(80, 60), MouseButton.Left);
            window.MouseUp(new Point(80, 60), MouseButton.Left);
            Assert.Single(moves);
            Assert.True(state.IsRowSelected(b));
        }

        [AvaloniaFact]
        public void Transport_Buttons_TogglePlay_Step_Clamp_FrameBoxSync()
        {
            var bar = new TransportBar { RangeStart = 0, RangeEnd = 10, Playhead = 5 };
            var window = new Window { Content = bar, Width = 400, Height = 60 };
            window.Show();
            window.UpdateLayout();
            Assert.NotNull(bar.PlayPauseButton);
            Assert.NotNull(bar.FrameBox);
            Assert.Equal(5, bar.FrameBox!.Value);

            var moves = new List<long>();
            bar.PlayheadChanged += (_, e) => moves.Add(e.NewTick);
            bar.PlayPauseButton!.RaiseEvent(new Avalonia.Interactivity.RoutedEventArgs(Button.ClickEvent));
            Assert.True(bar.IsPlaying);
            Assert.Contains(":playing", bar.Classes);

            bar.MoveTo(20); // 範囲へクランプ
            Assert.Equal(10, bar.Playhead);
            bar.MoveTo(-3);
            Assert.Equal(0, bar.Playhead);
            Assert.Equal(new long[] { 10, 0 }, moves);
            Assert.Equal(0, bar.FrameBox.Value);

            bar.Playhead = 7; // コードからの代入はイベント無し
            Assert.Equal(2, moves.Count);
            Assert.Equal(7, bar.FrameBox.Value);
        }
    }
}
