using System.Linq;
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
        public void Selection_FillsBoxes_MultiShowsUnset_AndTimeShowsTheEarliestKey()
        {
            (CurveKeyInspector ins, CurveEditorState s, FloatCurve c) = Mount();
            uint a = c.AddKey(20, 1.5f, tangentMode: TangentMode.User);
            uint b = c.AddKey(60, 1.5f, tangentMode: TangentMode.User);
            c.SetKey(c.Keys[0].WithSlopes(2, 2));
            c.SetKey(c.Keys[1].WithSlopes(3, 3));

            s.Select(new KeyRef(0, a));
            Assert.DoesNotContain(":empty", ins.Classes);
            Assert.True(ins.TimeBox!.IsEnabled);
            Assert.Same(ins.TimeFramesBox, ins.TimeBox); // フレーム表示 = 整数の欄
            Assert.Equal(20, ins.TimeFramesBox!.Value);
            Assert.Equal(1.5, ins.ValueBox!.Value, 6);
            Assert.Equal(2, ins.InSlopeBox!.Value, 6);
            Assert.False(ins.InSlopeBox.IsValueUnset);

            s.Select(new KeyRef(0, b), additive: true);
            Assert.Contains(":multi", ins.Classes);
            Assert.True(ins.TimeBox.IsEnabled);           // 複数でも編集できる(選択全体をずらす)
            Assert.Equal(20, ins.TimeFramesBox.Value);    // 最も早いキー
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
        private static (CurveKeyInspector Inspector, CurveEditorState State, FloatCurve Curve) MountWeightable(bool supportsWeights)
        {
            var time = new TimeViewport { Rate = new TimeRate(1000, 1) };
            time.SetRange(0, 1000);
            var state = new CurveEditorState(time);
            var curve = new FloatCurve(new TimeRate(1000, 1)) { SupportsWeightedTangents = supportsWeights };
            curve.AddKey(0, 0, tangentMode: TangentMode.User);
            curve.AddKey(600, 1, tangentMode: TangentMode.User);
            curve.AddKey(900, 0, tangentMode: TangentMode.User);
            state.AddTrack(curve, "A");
            var inspector = new CurveKeyInspector { State = state };
            var window = new Window { Content = inspector, Width = 900, Height = 60 };
            window.Show();
            window.UpdateLayout();
            return (inspector, state, curve);
        }

        [AvaloniaFact]
        public void WeightBoxes_OnlyForWeightableTracks()
        {
            (CurveKeyInspector plain, CurveEditorState ps, FloatCurve pc) = MountWeightable(supportsWeights: false);
            ps.Select(new KeyRef(0, pc.Keys[1].Id));
            Assert.DoesNotContain(":weightable", plain.Classes);
            Assert.False(plain.InWeightBox!.IsEffectivelyVisible);

            (CurveKeyInspector ins, CurveEditorState s, FloatCurve c) = MountWeightable(supportsWeights: true);
            s.Select(new KeyRef(0, c.Keys[1].Id));
            Assert.Contains(":weightable", ins.Classes);
            Assert.True(ins.InWeightBox!.IsEffectivelyVisible);
            Assert.True(ins.InWeightBox.IsValueUnset); // まだ重み付きではない
            Assert.True(ins.OutWeightBox!.IsValueUnset);
        }

        [AvaloniaFact]
        public void TypingWeight_MakesSideWeighted_ClampsToSegment_AndBracketsEdit()
        {
            (CurveKeyInspector ins, CurveEditorState s, FloatCurve c) = MountWeightable(supportsWeights: true);
            s.Select(new KeyRef(0, c.Keys[1].Id));
            int started = 0, ended = 0;
            s.EditStarted += () => started++;
            s.EditEnded += _ => ended++;

            ins.OutWeightBox!.BeginEdit();
            ins.OutWeightBox.Text = "0.12";
            ins.OutWeightBox.CommitEdit();
            CurveKey k = c.Keys[1];
            Assert.Equal(TangentWeight.Out, k.Weights);
            Assert.Equal(0.12f, k.OutWeight, 5);
            Assert.Equal(0.12, ins.OutWeightBox.Value, 5);
            Assert.True(ins.InWeightBox!.IsValueUnset); // 入側は重み無しのまま
            Assert.Equal(1, started);
            Assert.Equal(1, ended);

            // 区間長(次の区間 0.3 秒)を超える値は頭打ち。
            ins.OutWeightBox.BeginEdit();
            ins.OutWeightBox.Text = "5";
            ins.OutWeightBox.CommitEdit();
            Assert.Equal(0.3f, c.Keys[1].OutWeight, 5);
        }

        [AvaloniaFact]
        public void Weights_MultiSelection_ShowsCommonValue_AndSkipsSideWithoutSegment()
        {
            (CurveKeyInspector ins, CurveEditorState s, FloatCurve c) = MountWeightable(supportsWeights: true);
            s.Select(new KeyRef(0, c.Keys[0].Id));
            s.Select(new KeyRef(0, c.Keys[1].Id), additive: true);
            s.SetSelectedWeight(inSide: true, 0.1);
            // 先頭キーの入側には区間が無いので触らない。2 番目だけが重み付き → 共通値 0.1。
            Assert.Equal(TangentWeight.None, c.Keys[0].Weights);
            Assert.Equal(TangentWeight.In, c.Keys[1].Weights);
            Assert.Equal(0.1, ins.InWeightBox!.Value, 5);
            Assert.False(ins.InWeightBox.IsValueUnset);

            s.SetSelectedWeight(inSide: false, 0.2);
            Assert.Equal(0.2, ins.OutWeightBox!.Value, 5);
            c.SetKey(c.Keys[1] with { OutWeight = 0.25f });
            Assert.True(ins.OutWeightBox.IsValueUnset); // 0.2 と 0.25 で揃っていない
        }

        [AvaloniaFact]
        public void SecondsView_TimeIsInSeconds_AndTypingMovesTheSelectionKeepingSpacing()
        {
            (CurveKeyInspector ins, CurveEditorState s, FloatCurve c) = Mount();
            s.Time.DisplayMode = TimeDisplayMode.Seconds; // 30 tick/秒
            uint a = c.AddKey(15, 0);
            uint b = c.AddKey(45, 1);
            c.AddKey(90, 2);
            s.Select(new KeyRef(0, a));
            s.Select(new KeyRef(0, b), additive: true);
            Assert.Same(ins.TimeSecondsBox, ins.TimeBox); // 秒表示 = 小数の欄だけを出す
            Assert.True(ins.TimeSecondsBox!.IsVisible);
            Assert.False(ins.TimeFramesBox!.IsVisible);
            Assert.Equal(0.5, ins.TimeSecondsBox.Value, 6); // 15 tick = 0.5 秒

            ins.TimeBox.BeginEdit();
            ins.TimeBox.Text = "0.5+0.2";                 // 式 = 相対移動
            ins.TimeBox.CommitEdit();
            Assert.Equal(new long[] { 21, 51, 90 }, c.Keys.Select(k => k.Tick)); // 0.7 秒 = 21 tick、間隔 30 を保つ

            // 未選択キー(90)に重なる移動は拒否して欄を戻す。
            ins.TimeBox.BeginEdit();
            ins.TimeBox.Text = "2";                       // 60 tick → 2 つ目が 90 に重なる
            ins.TimeBox.CommitEdit();
            Assert.Equal(new long[] { 21, 51, 90 }, c.Keys.Select(k => k.Tick));
            Assert.Equal(0.7, ins.TimeSecondsBox.Value, 6);
        }
    }
}
