using System;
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
    /// ChannelValueBox(見出し列の値欄)と TrackValueColumn(行に揃えて並べる列)。
    /// 状態の擬似クラス、クリック入力 → Enter でのイベント列、キーマーククリック、列の生成と再生ヘッド追従、Source への書き込み。
    /// </summary>
    public sealed class ChannelValueBoxTests
    {
        [AvaloniaFact]
        public void KeyState_MapsToPseudoClasses_AndTemplateApplies()
        {
            var box = new ChannelValueBox { Value = 1.5, KeyState = ChannelKeyState.Keyed, Width = 100 };
            var window = new Window { Content = box, Width = 200, Height = 40 };
            window.Show();
            window.UpdateLayout();
            Assert.NotNull(box.ValueBox);
            Assert.Equal(1.5, box.ValueBox!.Value);
            Assert.Contains(":keyed", box.Classes);
            box.KeyState = ChannelKeyState.Animated;
            Assert.DoesNotContain(":keyed", box.Classes);
            Assert.Contains(":animated", box.Classes);
            box.KeyState = ChannelKeyState.Partial;
            Assert.Contains(":partial", box.Classes);
            box.KeyState = ChannelKeyState.Dirty;
            Assert.Contains(":dirty", box.Classes);
        }

        [AvaloniaFact]
        public void ClickTypeEnter_RaisesStartChangedEnded_AndKeyClick()
        {
            var box = new ChannelValueBox { Value = 2, Width = 120, HorizontalAlignment = Avalonia.Layout.HorizontalAlignment.Left, VerticalAlignment = Avalonia.Layout.VerticalAlignment.Top };
            var window = new Window { Content = box, Width = 200, Height = 40 };
            window.Show();
            window.UpdateLayout();
            var log = new List<string>();
            box.ValueEditStarted += (_, _) => log.Add("start");
            box.ValueChanged += (_, e) => log.Add($"value:{e.NewValue}");
            box.ValueEditEnded += (_, _) => log.Add("end");
            box.KeyClicked += (_, _) => log.Add("key");

            // 値欄(右側)をクリック → 編集モード → 全選択済みなので打ち直し → Enter
            window.MouseDown(new Point(80, 9), MouseButton.Left);
            window.MouseUp(new Point(80, 9), MouseButton.Left);
            Assert.True(box.IsEditing);
            window.KeyTextInput("7.5");
            window.KeyPressQwerty(PhysicalKey.Enter, RawInputModifiers.None);
            Assert.False(box.IsEditing);
            Assert.Equal(7.5, box.Value);
            Assert.Equal(new[] { "start", "value:7.5", "end" }, log);

            // 編集中でなければ K = キーマーク
            log.Clear();
            box.Focus();
            window.KeyPressQwerty(PhysicalKey.K, RawInputModifiers.None);
            Assert.Equal(new[] { "key" }, log);

            // 流し込みは編集中でなければ反映される
            box.Value = 3;
            Assert.Equal(3, box.ValueBox!.Value);
        }

        [AvaloniaFact]
        public void ToggleAndChoice_UseButtonInsteadOfNumber()
        {
            var box = new ChannelValueBox { Kind = ChannelValueKind.Toggle, Value = 0, Width = 120 };
            var window = new Window { Content = box, Width = 200, Height = 40 };
            window.Show();
            window.UpdateLayout();
            Assert.Contains(":toggle", box.Classes);
            Assert.False(box.ValueBox!.IsVisible);
            Assert.True(box.ChoiceButton!.IsVisible);
            Assert.Equal("Off", box.ChoiceText);
            var log = new List<string>();
            box.ValueEditStarted += (_, _) => log.Add("start");
            box.ValueChanged += (_, e) => log.Add($"value:{e.NewValue}");
            box.ValueEditEnded += (_, _) => log.Add("end");
            box.ChoiceButton.RaiseEvent(new Avalonia.Interactivity.RoutedEventArgs(Button.ClickEvent));
            Assert.Equal(1, box.Value);
            Assert.Equal("On", box.ChoiceText);
            Assert.Contains(":on", box.Classes);
            Assert.Equal(new[] { "start", "value:1", "end" }, log);

            box.Kind = ChannelValueKind.Choice;
            box.ChoiceNames = new[] { "Static", "Kinematic", "Dynamic" };
            box.ChoiceValues = new double[] { 0, 1, 2 };
            box.Value = 2;
            Assert.Contains(":choice", box.Classes);
            Assert.Equal("Dynamic", box.ChoiceText);
            box.CommitDiscrete(1);
            Assert.Equal("Kinematic", box.ChoiceText);
        }

        private sealed class FakeSource : IChannelValueSource
        {
            public readonly List<string> Log = new();

            public IReadOnlyList<ChannelValueInfo> ChannelsOf(TrackRow row, long playhead)
            {
                if (row.Name is "Sections" or "Parent") { return Array.Empty<ChannelValueInfo>(); }
                int n = row.Name == "Vec" ? 3 : 1;
                var list = new ChannelValueInfo[n];
                for (int i = 0; i < n; i++)
                {
                    list[i] = new ChannelValueInfo($"c{i}", playhead + i, playhead == 10 ? ChannelKeyState.Keyed : ChannelKeyState.Animated, n > 1 ? i : -1);
                }
                return list;
            }

            public void BeginChannelEdit(TrackRow row, int channel) => Log.Add($"begin {row.Name}[{channel}]");
            public void SetChannelValue(TrackRow row, int channel, long playhead, double value) => Log.Add($"set {row.Name}[{channel}]@{playhead}={value}");
            public void EndChannelEdit(TrackRow row, int channel) => Log.Add($"end {row.Name}[{channel}]");
            public void ToggleChannelKey(TrackRow row, int channel, long playhead) => Log.Add($"toggle {row.Name}[{channel}]@{playhead}");
            public event Action? ValuesChanged;
            public void Raise() => ValuesChanged?.Invoke();
        }

        [AvaloniaFact]
        public void Column_BuildsBoxesPerChannel_AlignedToRows_FollowsPlayhead_WritesToSource()
        {
            var time = new TimeViewport();
            time.SetRange(0, 100);
            var state = new TrackAreaState(time);
            var parent = new TrackRow("Parent");
            parent.Children.Add(new TrackRow("Vec", keys: new EventKeyChannel()));
            parent.Children.Add(new TrackRow("Scalar", keys: new EventKeyChannel()));
            parent.Children.Add(new TrackRow("Sections", sections: new SectionChannel()));
            state.Rows.Add(parent);
            var source = new FakeSource();
            var column = new TrackValueColumn { State = state, Source = source, Width = 180 };
            var window = new Window { Content = column, Width = 180, Height = 200 };
            window.Show();
            window.UpdateLayout();

            // Parent(まとめ行)は値欄なし、Vec = 3、Scalar = 1、Sections = 0
            Assert.Equal(4, column.Boxes.Count());
            ChannelValueBox vec1 = column.BoxOf(parent.Children[0], 1)!;
            ChannelValueBox scalar = column.BoxOf(parent.Children[1], 0)!;
            Assert.Equal(1, vec1.Value);
            Assert.NotNull(vec1.AxisBrush);
            Assert.Null(scalar.AxisBrush);
            // 行 1(Vec)の中心 y=36 に揃う
            Assert.InRange(vec1.Bounds.Y + vec1.Bounds.Height / 2, 30, 42);
            Assert.InRange(scalar.Bounds.Y + scalar.Bounds.Height / 2, 54, 66);

            column.Playhead = 10;
            Assert.Equal(11, vec1.Value);
            Assert.Equal(ChannelKeyState.Keyed, vec1.KeyState);

            // 折りたたむと子行の欄が消える
            parent.IsExpanded = false;
            window.UpdateLayout();
            Assert.Empty(column.Boxes);
            parent.IsExpanded = true;
            window.UpdateLayout();
            Assert.Equal(4, column.Boxes.Count());

            // 値欄 → Source(begin / set@playhead / end)、キーマーク → toggle
            scalar = column.BoxOf(parent.Children[1], 0)!;
            Point p = scalar.TranslatePoint(new Point(scalar.Bounds.Width - 10, scalar.Bounds.Height / 2), window)!.Value;
            window.MouseDown(p, MouseButton.Left);
            window.MouseUp(p, MouseButton.Left);
            window.KeyTextInput("42");
            window.KeyPressQwerty(PhysicalKey.Enter, RawInputModifiers.None);
            Assert.Equal(new[] { "begin Scalar[0]", "set Scalar[0]@10=42", "end Scalar[0]" }, source.Log);
            source.Log.Clear();
            scalar.Focus();
            window.KeyPressQwerty(PhysicalKey.K, RawInputModifiers.None);
            Assert.Equal(new[] { "toggle Scalar[0]@10" }, source.Log);
        }
    }
}
