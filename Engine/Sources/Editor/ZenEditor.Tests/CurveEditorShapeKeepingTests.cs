using System;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 編集しても形を壊さない操作: コピー&ペーストがキーの形(重み含む)を保ち、レートを換算すること、
    /// 形状維持のキー挿入が曲線を変えないこと。
    /// </summary>
    public class CurveEditorShapeKeepingTests
    {
        private static (CurveEditorState S, FloatCurve C) Make(TimeRate rate, bool weighted = false)
        {
            var time = new TimeViewport { PixelWidth = 1000, Rate = rate };
            time.SetRange(0, 100);
            var s = new CurveEditorState(time);
            s.Values.PixelHeight = 500;
            s.Values.SetRange(-10, 10);
            var c = new FloatCurve(rate) { SupportsWeightedTangents = weighted };
            s.AddTrack(c, "A");
            return (s, c);
        }

        /// <summary>区間全体を細かく評価した値の列(形の比較用)。</summary>
        private static float[] Sample(ICurveModel m, long from, long to, int steps = 400) =>
            Enumerable.Range(0, steps + 1).Select(i => m.Evaluate(from + (to - from) * (double)i / steps)).ToArray();

        private static void AssertSameShape(float[] before, float[] after)
        {
            double worst = before.Zip(after, (a, b) => Math.Abs(a - b)).Max();
            Assert.True(worst < 1e-4, $"形が変わった(最大差 {worst})");
        }

        // ---- コピー&ペースト ----

        [Fact]
        public void Paste_RestoresWeights()
        {
            (CurveEditorState s, FloatCurve c) = Make(TimeRate.Fps30, weighted: true);
            uint a = c.AddKey(0, 0, tangentMode: TangentMode.User);
            c.SetKey(c.Keys[0] with { OutSlope = 5, Weights = TangentWeight.Both, InWeight = 0.2f, OutWeight = 0.3f });
            s.Select(new KeyRef(0, a));
            CurveClipboard clip = s.CopySelected();

            s.Paste(clip, 60);
            CurveKey pasted = c.Keys.Single(k => k.Tick == 60);
            Assert.Equal(TangentWeight.Both, pasted.Weights);
            Assert.Equal(0.2f, pasted.InWeight);
            Assert.Equal(0.3f, pasted.OutWeight);
            Assert.Equal(5, pasted.OutSlope);
        }

        [Fact]
        public void Paste_ConvertsTimeBetweenRates_KeepingSeconds()
        {
            // 1000 tick/秒の資産で 1 秒間隔 → 30 tick/秒へ貼っても 1 秒間隔(30 tick)。
            (CurveEditorState src, FloatCurve srcCurve) = Make(new TimeRate(1000, 1));
            srcCurve.AddKey(0, 0);
            srcCurve.AddKey(1000, 1);
            srcCurve.AddKey(2500, 2);
            src.SelectAll();
            CurveClipboard clip = src.CopySelected();
            Assert.Equal(new TimeRate(1000, 1), clip.Rate);

            (CurveEditorState dst, FloatCurve dstCurve) = Make(TimeRate.Fps30);
            Assert.Equal(3, dst.Paste(clip, 10));
            Assert.Equal(new long[] { 10, 40, 85 }, dstCurve.Keys.Select(k => k.Tick));
        }

        [Fact]
        public void Paste_SingleCurveCopy_GoesToTheSelectedCurve()
        {
            (CurveEditorState s, FloatCurve x) = Make(TimeRate.Fps30);
            var y = new FloatCurve(TimeRate.Fps30);
            s.AddTrack(y, "Y", 1);
            uint xa = x.AddKey(0, 3);
            x.AddKey(10, 4);
            uint ya = y.AddKey(50, 0);
            s.Select(new KeyRef(0, xa));
            s.Select(new KeyRef(0, x.Keys[1].Id), additive: true);
            CurveClipboard clip = s.CopySelected();

            s.Select(new KeyRef(1, ya)); // Y を選んでから貼る
            Assert.Equal(2, s.Paste(clip, 60));
            Assert.Equal(new long[] { 50, 60, 70 }, y.Keys.Select(k => k.Tick));
            Assert.Equal(2, x.Keys.Count);                 // X には入らない
            Assert.All(s.Selection, r => Assert.Equal(1, r.Curve));

            s.ClearSelection();                            // 選択が無ければ元のカーブ番号
            s.Paste(clip, 80);
            Assert.Equal(new long[] { 0, 10, 80, 90 }, x.Keys.Select(k => k.Tick));
        }

        // ---- 形状維持のキー挿入 ----

        [Fact]
        public void Insert_IntoAutoCurve_KeepsTheShape_AndFreezesNeighbours()
        {
            (CurveEditorState s, FloatCurve c) = Make(TimeRate.Fps30);
            c.AddKey(0, 0);
            c.AddKey(30, 8);
            c.AddKey(60, -2);
            c.AddKey(90, 5);
            float[] before = Sample(c, -10, 100);

            Assert.Equal(1, s.InsertKeysAtTick(47));
            Assert.Equal(5, c.Keys.Count);
            AssertSameShape(before, Sample(c, -10, 100));
            Assert.Equal(TangentMode.User, c.Keys.Single(k => k.Tick == 47).TangentMode);
            Assert.Equal(TangentMode.User, c.Keys.Single(k => k.Tick == 30).TangentMode); // 隣は今の傾きで固定
            Assert.Equal(TangentMode.User, c.Keys.Single(k => k.Tick == 60).TangentMode);
            Assert.Equal(TangentMode.Auto, c.Keys.Single(k => k.Tick == 0).TangentMode);  // 隣でなければそのまま
        }

        [Fact]
        public void Insert_IntoWeightedSegment_SplitsTheBezier_KeepingTheShape()
        {
            (CurveEditorState s, FloatCurve c) = Make(TimeRate.Fps30, weighted: true);
            c.AddKey(0, 0, tangentMode: TangentMode.User);
            c.AddKey(60, 4, tangentMode: TangentMode.User);
            c.SetKey(c.Keys[0] with { OutSlope = 12, Weights = TangentWeight.Out, OutWeight = 1.2f });
            c.SetKey(c.Keys[1] with { InSlope = -3, Weights = TangentWeight.In, InWeight = 0.2f });
            float[] before = Sample(c, 0, 60);

            s.InsertKeysAtTick(20);
            AssertSameShape(before, Sample(c, 0, 60));
            CurveKey mid = c.Keys.Single(k => k.Tick == 20);
            Assert.Equal(TangentWeight.Both, mid.Weights);
        }

        [Fact]
        public void Insert_OnLinearAndBrokenSegments_KeepsTheShape()
        {
            (CurveEditorState s, FloatCurve c) = Make(TimeRate.Fps30);
            c.AddKey(0, 0, CurveInterpolation.Linear, TangentMode.User);
            c.AddKey(30, 6, CurveInterpolation.Cubic, TangentMode.Broken);
            c.SetKey(c.Keys[1].WithSlopes(-4, 9));
            c.AddKey(80, 1, CurveInterpolation.Cubic, TangentMode.AutoSmooth);
            float[] before = Sample(c, 0, 80);

            s.InsertKeysAtTick(12);  // 線形区間
            s.ClearSelection();
            s.InsertKeysAtTick(55);  // Broken → AutoSmooth の 3 次区間
            AssertSameShape(before, Sample(c, 0, 80));
            Assert.Equal(5, c.Keys.Count);
        }

        [Fact]
        public void Insert_AtAnExistingKey_KeepsThatKey()
        {
            (CurveEditorState s, FloatCurve c) = Make(TimeRate.Fps30);
            uint a = c.AddKey(30, 2, tangentMode: TangentMode.Broken);
            c.SetKey(c.Keys[0].WithSlopes(1, -1));
            s.InsertKeysAtTick(30);
            CurveKey k = Assert.Single(c.Keys);
            Assert.Equal(a, k.Id);                         // 置き換えない = 接線を失わない
            Assert.Equal((1f, -1f), (k.InSlope, k.OutSlope));
        }

        [Fact]
        public void AddKeyOnCurve_KeepsTheShape()
        {
            (CurveEditorState s, FloatCurve c) = Make(TimeRate.Fps30);
            c.AddKey(0, 0);
            c.AddKey(40, 7);
            c.AddKey(90, -3);
            float[] before = Sample(c, 0, 90);
            Assert.NotNull(s.AddKeyOnCurve(0, 650)); // 65 tick
            AssertSameShape(before, Sample(c, 0, 90));
        }

        // ---- 表示(ズーム) ----

        private static double Aspect(CurveEditorState s) =>
            (s.Time.ViewEnd - s.Time.ViewStart) / (s.Values.Max - s.Values.Min);

        [Fact]
        public void WheelZoom_PastTheLimit_ThenBack_KeepsTheAspectRatio()
        {
            // 片方の軸だけ頭打ちになって縦横比が崩れる(戻すと横に潰れて見える)ことがない。
            (CurveEditorState s, _) = Make(new TimeRate(1000, 1));
            double before = Aspect(s);
            const double step = 1.2;
            int moved = 0;
            for (int i = 0; i < 400; i++)
            {
                if (s.ZoomBothAt(500, 250, step) != 1) { moved++; }
            }
            Assert.True(moved < 400);                                  // どこかで頭打ちになっている
            Assert.Equal(1, before / Aspect(s), 6);                    // 頭打ちでも比は同じ
            for (int i = 0; i < 400; i++)
            {
                s.ZoomBothAt(500, 250, 1 / step);
            }
            Assert.Equal(1, before / Aspect(s), 6);
        }

        [Fact]
        public void WheelZoomOut_StopsBothAxes_WhenTimeHitsTheScrollRange()
        {
            (CurveEditorState s, _) = Make(TimeRate.Fps30);
            s.Time.SetScrollLimits(0, 200);
            double before = Aspect(s);
            for (int i = 0; i < 50; i++)
            {
                s.ZoomBothAt(500, 250, 1 / 1.2);
            }
            Assert.Equal(200, s.Time.ViewEnd - s.Time.ViewStart, 3);   // 時間はスクロール範囲いっぱい
            Assert.Equal(1, before / Aspect(s), 6);
        }
    }
}
