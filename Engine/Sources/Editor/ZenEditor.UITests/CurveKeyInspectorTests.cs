using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.UITests
{
    /// <summary>
    /// CurveKeyInspector(選択キーの数値入力欄)。テンプレート適用・選択との同期(単一/複数/なし)・
    /// 入力からモデルへの書き込み・編集スコープの括りを検証する。
    /// </summary>
    public sealed class CurveKeyInspectorTests
    {
        private static (CurveKeyInspector Inspector, CurveEditorState State, FloatCurve Curve) Mount()
        {
            var time = new TimeViewport();
            time.SetRange(0, 100);
            var state = new CurveEditorState(time);
            var curve = new FloatCurve(TimeRate.Fps30);
            state.AddTrack(curve, "A");
            var inspector = new CurveKeyInspector { State = state };
            var window = new Window { Content = inspector, Width = 600, Height = 60 };
            window.Show();
            window.UpdateLayout();
            return (inspector, state, curve);
        }

        [AvaloniaFact]
        public void Template_Applies_AndEmptySelectionDisablesAll()
        {
            (CurveKeyInspector ins, _, _) = Mount();
            Assert.NotNull(ins.TimeBox);
            Assert.NotNull(ins.ValueBox);
            Assert.NotNull(ins.InSlopeBox);
            Assert.NotNull(ins.OutSlopeBox);
            Assert.Contains(":empty", ins.Classes);
            Assert.False(ins.TimeBox!.IsEnabled);
            Assert.False(ins.ValueBox!.IsEnabled);
            Assert.True(ins.ValueBox.IsValueUnset);
        }

        [AvaloniaFact]
        public void Selection_FillsBoxes_MultiShowsUnsetAndDisablesTime()
        {
            (CurveKeyInspector ins, CurveEditorState s, FloatCurve c) = Mount();
            uint a = c.AddKey(20, 1.5f, tangentMode: TangentMode.User);
            uint b = c.AddKey(60, 1.5f, tangentMode: TangentMode.User);
            c.SetKey(c.Keys[0].WithSlopes(2, 2));
            c.SetKey(c.Keys[1].WithSlopes(3, 3));

            s.Select(new KeyRef(0, a));
            Assert.DoesNotContain(":empty", ins.Classes);
            Assert.True(ins.TimeBox!.IsEnabled);
            Assert.Equal(20, ins.TimeBox.Value);
            Assert.Equal(1.5, ins.ValueBox!.Value, 6);
            Assert.Equal(2, ins.InSlopeBox!.Value, 6);
            Assert.False(ins.InSlopeBox.IsValueUnset);

            s.Select(new KeyRef(0, b), additive: true);
            Assert.Contains(":multi", ins.Classes);
            Assert.False(ins.TimeBox.IsEnabled);
            Assert.True(ins.TimeBox.IsValueUnset);
            Assert.False(ins.ValueBox.IsValueUnset); // 1.5 で揃っている
            Assert.True(ins.InSlopeBox.IsValueUnset); // 2 と 3
        }

        [AvaloniaFact]
        public void Typing_WritesToModel_AndBracketsEdit()
        {
            (CurveKeyInspector ins, CurveEditorState s, FloatCurve c) = Mount();
            uint a = c.AddKey(20, 0);
            s.Select(new KeyRef(0, a));
            int started = 0, ended = 0;
            s.EditStarted += () => started++;
            s.EditEnded += _ => ended++;

            ins.TimeBox!.BeginEdit();
            ins.TimeBox.Text = "35";
            ins.TimeBox.CommitEdit();
            c.TryGetKey(a, out CurveKey k);
            Assert.Equal(35, k.Tick);

            ins.ValueBox!.BeginEdit();
            ins.ValueBox.Text = "2.25";
            ins.ValueBox.CommitEdit();
            c.TryGetKey(a, out k);
            Assert.Equal(2.25f, k.Value);

            ins.OutSlopeBox!.BeginEdit();
            ins.OutSlopeBox.Text = "6";
            ins.OutSlopeBox.CommitEdit();
            c.TryGetKey(a, out k);
            Assert.Equal(TangentMode.User, k.TangentMode);
            Assert.Equal(6, k.OutSlope);
            Assert.Equal(6, k.InSlope);
            Assert.Equal(6, ins.InSlopeBox!.Value, 6); // 連動して欄も更新される

            Assert.Equal(3, started);
            Assert.Equal(3, ended);

            // 外部からの変更は欄へ反映され、モデルへエコーしない
            c.SetKey(k.WithValue(9));
            Assert.Equal(9, ins.ValueBox.Value, 6);
            Assert.Equal(3, started);
        }
    }
}
