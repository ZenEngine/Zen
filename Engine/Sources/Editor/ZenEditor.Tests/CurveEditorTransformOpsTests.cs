using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 複数キーの変形と補助操作: 変形ボックス(辺/角のつまみ・Alt で中心基点・衝突保護)、数値 Retime、整列 / 等間隔、
    /// キー/再生ヘッドへの吸着、時間スナップの絶対 tick 化、接線操作(主キーへ一致・Broken の統一・重みのリセット)。
    /// </summary>
    public class CurveEditorTransformOpsTests
    {
        // 1000×500px、時間 0..100 tick(10px/tick)、値 -10..+10(25px/値)。x = tick*10、y = (10 - v)*25。
        private static (CurveEditorState S, FloatCurve C) Make(bool weighted = false)
        {
            var time = new TimeViewport { PixelWidth = 1000 };
            time.SetRange(0, 100);
            var s = new CurveEditorState(time);
            s.Values.PixelHeight = 500;
            s.Values.SetRange(-10, 10);
            var c = new FloatCurve(TimeRate.Fps30) { SupportsWeightedTangents = weighted };
            s.AddTrack(c, "A");
            return (s, c);
        }

        private static double X(double tick) => tick * 10;
        private static double Y(double value) => (10 - value) * 25;

        [Fact]
        public void TransformBox_AppearsForTwoOrMoreSelectedKeys()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(10, 0, tangentMode: TangentMode.User);
            uint b = c.AddKey(30, 4, tangentMode: TangentMode.User);
            s.Select(new KeyRef(0, a));
            Assert.Null(s.TransformBox);
            s.Select(new KeyRef(0, b), additive: true);
            (double x0, double y0, double x1, double y1) = s.TransformBox!.Value;
            Assert.Equal(X(10) - s.TransformBoxPadding, x0, 6);
            Assert.Equal(X(30) + s.TransformBoxPadding, x1, 6);
            Assert.Equal(Y(4) - s.TransformBoxPadding, y0, 6);
            Assert.Equal(Y(0) + s.TransformBoxPadding, y1, 6);
            s.ShowTransformBox = false;
            Assert.Null(s.TransformBox);
        }

        [Fact]
        public void TransformBox_RightHandle_ScalesTimeAroundLeftEdge_AsOneEdit()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            c.AddKey(10, 0, tangentMode: TangentMode.User);
            c.AddKey(20, 2, tangentMode: TangentMode.User);
            c.AddKey(30, 4, tangentMode: TangentMode.User);
            c.SetKey(c.Keys[1].WithSlopes(3, 3));
            s.SelectAll();
            var started = 0;
            var ended = new List<bool>();
            s.EditStarted += () => started++;
            s.EditEnded += e => ended.Add(e);

            (double, double, double, double) box = s.TransformBox!.Value;
            (double hx, double hy) = CurveEditorState.TransformHandlePosition(box, TransformBoxHandle.Right);
            Assert.Equal(CurveHitKind.TransformHandle, s.HitTest(hx, hy).Kind);
            Assert.True(s.PointerDown(hx, hy, EditModifiers.None));
            s.PointerMove(hx + X(20), hy); // 右辺を +20 tick = 幅 20 → 40(2 倍)
            s.PointerUp(hx + X(20), hy);

            Assert.Equal(new long[] { 10, 30, 50 }, c.Keys.Select(k => k.Tick));
            Assert.Equal(new float[] { 0, 2, 4 }, c.Keys.Select(k => k.Value)); // 辺は 1 軸だけ
            Assert.Equal(1.5f, c.Keys[1].OutSlope, 4); // 時間 2 倍 → 傾き半分
            Assert.Equal(1, started);
            Assert.Equal(new[] { false }, ended);
        }

        [Fact]
        public void TransformBox_AltScalesFromCenter_AndTopScalesValues()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            c.AddKey(20, 0, tangentMode: TangentMode.User);
            c.AddKey(40, 4, tangentMode: TangentMode.User);
            s.SelectAll();
            (double, double, double, double) box = s.TransformBox!.Value;
            (double hx, double hy) = CurveEditorState.TransformHandlePosition(box, TransformBoxHandle.Right);
            s.PointerDown(hx, hy, EditModifiers.None);
            s.PointerMove(hx + X(10), hy, EditModifiers.Alt); // 中心(30)基点で幅 20 → 40
            s.PointerUp(hx + X(10), hy);
            Assert.Equal(new long[] { 10, 50 }, c.Keys.Select(k => k.Tick));

            box = s.TransformBox!.Value;
            (double tx, double ty) = CurveEditorState.TransformHandlePosition(box, TransformBoxHandle.Top);
            s.PointerDown(tx, ty, EditModifiers.None);
            s.PointerMove(tx, ty - 4 * 25); // 上辺(値 4)を +4 → 値域 0..8(下辺基点で 2 倍)
            s.PointerUp(tx, ty - 4 * 25);
            Assert.Equal(new float[] { 0, 8 }, c.Keys.Select(k => k.Value));
        }

        [Fact]
        public void TransformBox_NeverCollapsesOntoUnselectedKeys()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(10, 0);
            uint b = c.AddKey(20, 1);
            c.AddKey(40, 2); // 未選択
            s.SelectMany(new[] { new KeyRef(0, a), new KeyRef(0, b) });
            (double, double, double, double) box = s.TransformBox!.Value;
            (double hx, double hy) = CurveEditorState.TransformHandlePosition(box, TransformBoxHandle.Right);
            s.PointerDown(hx, hy, EditModifiers.None);
            s.PointerMove(hx + X(5), hy);  // 幅 10 → 15: 20 → 25(ok)
            s.PointerMove(hx + X(20), hy); // 幅 10 → 30: 20 → 40 は未選択キーと衝突 → 直前の倍率のまま
            s.PointerUp(hx + X(20), hy);
            Assert.Equal(new long[] { 10, 25, 40 }, c.Keys.Select(k => k.Tick));
            Assert.Equal(3, c.Keys.Count);
        }

        [Fact]
        public void ScaleSelected_RefusesToMergeKeys()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            c.AddKey(10, 0);
            c.AddKey(12, 1);
            s.SelectAll();
            Assert.False(s.ScaleSelected(0.01, 1, pivotTick: 0, pivotValue: 0)); // 両方 0 へ潰れる
            Assert.Equal(new long[] { 10, 12 }, c.Keys.Select(k => k.Tick));
        }

        [Fact]
        public void RetimeSelected_UsesPivot_AndScalesWeights()
        {
            (CurveEditorState s, FloatCurve c) = Make(weighted: true);
            c.AddKey(10, 0, tangentMode: TangentMode.User);
            c.AddKey(20, 1, tangentMode: TangentMode.User);
            c.SetKey(c.Keys[0] with { Weights = TangentWeight.Out, OutWeight = 0.1f });
            s.SelectAll();
            Assert.True(s.RetimeSelected(2, RetimePivot.Last));
            Assert.Equal(new long[] { 0, 20 }, c.Keys.Select(k => k.Tick));
            Assert.Equal(0.2f, c.Keys[0].OutWeight, 5);

            s.PlayheadTick = 30;
            Assert.True(s.RetimeSelected(0.5, RetimePivot.Playhead));
            Assert.Equal(new long[] { 15, 25 }, c.Keys.Select(k => k.Tick));
        }

        [Fact]
        public void AlignValues_And_Times()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            var d = new FloatCurve(TimeRate.Fps30);
            s.AddTrack(d, "B");
            uint a0 = c.AddKey(10, 1);
            uint a1 = c.AddKey(30, 5);
            uint b0 = d.AddKey(20, 3);
            s.SelectMany(new[] { new KeyRef(0, a0), new KeyRef(0, a1), new KeyRef(1, b0) });

            s.AlignSelectedValues(ValueAlignMode.Average);
            Assert.All(c.Keys.Concat(d.Keys), k => Assert.Equal(3f, k.Value, 5));

            // 時刻を最初(10)へ: カーブ A は 1 キーしか置けないので 30 のキーは動かない。B のキーは 10 へ。
            int skipped = s.AlignSelectedTimes(TimeAlignMode.Earliest);
            Assert.Equal(1, skipped);
            Assert.Equal(new long[] { 10, 30 }, c.Keys.Select(k => k.Tick));
            Assert.Equal(10, d.Keys[0].Tick);
        }

        [Fact]
        public void DistributeTimes_And_Values_KeepEnds()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            c.AddKey(0, 0);
            c.AddKey(5, 7);
            c.AddKey(8, 1);
            c.AddKey(40, 4);
            s.SelectAll();
            s.DistributeSelectedTimes();
            Assert.Equal(new long[] { 0, 13, 27, 40 }, c.Keys.Select(k => k.Tick));
            s.DistributeSelectedValues();
            Assert.Equal(0f, c.Keys[0].Value);
            Assert.Equal(4f, c.Keys[3].Value);
            Assert.Equal(4f * 13 / 40, c.Keys[1].Value, 5);
        }

        [Fact]
        public void SnapToKeys_And_Playhead_WhileDragging()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            var d = new FloatCurve(TimeRate.Fps30);
            s.AddTrack(d, "B");
            uint a = c.AddKey(10, 0);
            d.AddKey(33, 5);
            s.SnapToKeys = true;
            s.Select(new KeyRef(0, a));

            s.PointerDown(X(10), Y(0), EditModifiers.None);
            s.PointerMove(X(32.5), Y(0)); // 33 まで 5px 以内 → 吸着
            s.PointerUp(X(32.5), Y(0));
            Assert.Equal(33, c.Keys[0].Tick);

            s.PlayheadTick = 50;
            s.PointerDown(X(33), Y(0), EditModifiers.None);
            s.PointerMove(X(49.4), Y(0));
            s.PointerUp(X(49.4), Y(0));
            Assert.Equal(50, c.Keys[0].Tick);

            s.SnapToKeys = false;
            s.PointerDown(X(50), Y(0), EditModifiers.None);
            s.PointerMove(X(46.2), Y(0));
            s.PointerUp(X(46.2), Y(0));
            Assert.Equal(46, c.Keys[0].Tick);
        }

        [Fact]
        public void StepSnap_UsesAbsoluteTickOfGrabbedKey()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            s.Time.SnapMode = TimeSnapMode.Step;
            s.Time.SnapStepTicks = 10;
            uint a = c.AddKey(13, 0); // 格子から外れたキー
            s.Select(new KeyRef(0, a));
            s.PointerDown(X(13), Y(0), EditModifiers.None);
            s.PointerMove(X(21), Y(0));
            s.PointerUp(X(21), Y(0));
            Assert.Equal(20, c.Keys[0].Tick); // 13 + 8 = 21 → 格子 20 へ乗る
        }

        [Fact]
        public void MatchTangents_CopiesFromPrimary_AndUnifyAndResetWeights()
        {
            (CurveEditorState s, FloatCurve c) = Make(weighted: true);
            uint a = c.AddKey(0, 0, tangentMode: TangentMode.User);
            uint b = c.AddKey(30, 1, tangentMode: TangentMode.User);
            uint e = c.AddKey(60, 0, tangentMode: TangentMode.User);
            c.TryGetKey(a, out CurveKey ka);
            c.SetKey(ka with { TangentMode = TangentMode.Broken, InSlope = 1, OutSlope = 3, Weights = TangentWeight.Out, OutWeight = 0.25f });

            s.Select(new KeyRef(0, b));
            s.Select(new KeyRef(0, e), additive: true);
            s.Select(new KeyRef(0, a), additive: true); // 最後に選んだ = 主キー
            Assert.Equal(new KeyRef(0, a), s.PrimaryKey);
            Assert.True(s.MatchTangentsToPrimary());
            c.TryGetKey(b, out CurveKey kb);
            Assert.Equal(TangentMode.Broken, kb.TangentMode);
            Assert.Equal(3f, kb.OutSlope);
            Assert.Equal(TangentWeight.Out, kb.Weights);

            s.UnifyTangentsOfSelected();
            c.TryGetKey(b, out kb);
            Assert.Equal(TangentMode.User, kb.TangentMode);
            Assert.Equal(2f, kb.InSlope);
            Assert.Equal(2f, kb.OutSlope);

            s.ResetWeightsOfSelected();
            c.TryGetKey(b, out kb);
            Assert.Equal(1.0f / 3, kb.OutWeight, 5); // 次の区間 30 tick = 1 秒(30fps)の 1/3
        }
    }
}
