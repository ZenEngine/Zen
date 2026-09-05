using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Tests
{
    /// <summary>
    /// FloatCurve(編集モデル)・CurveMath(評価/自動タンジェント)・CookedFloatCurve(フラット表現)・CurveSet。
    /// 不変条件(昇順・ユニーク・安定 Id)、補間/外挿、Auto タンジェントの単調性、通知、cook 等価性。
    /// </summary>
    public class FloatCurveTests
    {
        private static FloatCurve Make30() => new(TimeRate.Fps30);

        [Fact]
        public void AddKey_KeepsSortedUnique_AndStableIds()
        {
            FloatCurve c = Make30();
            uint a = c.AddKey(30, 1);
            uint b = c.AddKey(0, 0);
            uint d = c.AddKey(60, 2);
            Assert.Equal(new long[] { 0, 30, 60 }, c.Keys.Select(k => k.Tick));
            Assert.Equal(1, c.IndexOf(a));
            Assert.Equal(0, c.IndexOf(b));
            Assert.Equal(2, c.IndexOf(d));
            Assert.True(a != b && b != d && a != d);

            // 同 tick は置換(旧キーは消え、新 Id)
            uint e = c.AddKey(30, 5);
            Assert.Equal(3, c.Keys.Count);
            Assert.Equal(-1, c.IndexOf(a));
            Assert.True(c.TryGetKey(e, out CurveKey ke));
            Assert.Equal(5, ke.Value);
        }

        [Fact]
        public void SetKey_MovesTick_KeepsId_ReplacesCollision()
        {
            FloatCurve c = Make30();
            uint a = c.AddKey(0, 0);
            uint b = c.AddKey(30, 1);
            uint d = c.AddKey(60, 2);
            c.TryGetKey(a, out CurveKey ka);
            Assert.True(c.SetKey(ka.WithTick(90)));
            Assert.Equal(new long[] { 30, 60, 90 }, c.Keys.Select(k => k.Tick));
            Assert.Equal(2, c.IndexOf(a));

            // 60 へ移動 = d を置換
            c.TryGetKey(a, out ka);
            Assert.True(c.SetKey(ka.WithTick(60)));
            Assert.Equal(new long[] { 30, 60 }, c.Keys.Select(k => k.Tick));
            Assert.Equal(-1, c.IndexOf(d));
            Assert.Equal(1, c.IndexOf(a));
            Assert.Equal(0, c.IndexOf(b));
            Assert.False(c.SetKey(new CurveKey(999, 0, 0, CurveInterpolation.Linear, TangentMode.User, 0, 0)));
        }

        [Fact]
        public void Evaluate_Interpolations()
        {
            FloatCurve c = Make30();
            c.AddKey(0, 0, CurveInterpolation.Constant, TangentMode.Flat);
            c.AddKey(30, 10, CurveInterpolation.Linear, TangentMode.Flat);
            c.AddKey(60, 20, CurveInterpolation.Cubic, TangentMode.Flat);
            c.AddKey(90, 30, CurveInterpolation.Cubic, TangentMode.Flat);

            Assert.Equal(0, c.Evaluate(15));      // Constant: 保持
            Assert.Equal(15, c.Evaluate(45), 5);  // Linear
            Assert.Equal(25, c.Evaluate(75), 5);  // Flat-Flat の Hermite は中点で中央値
            Assert.True(c.Evaluate(67) < 25 && c.Evaluate(67) > 20); // 単調
            Assert.Equal(30, c.Evaluate(90));
            Assert.Equal(0, c.Evaluate(0));
        }

        [Fact]
        public void Evaluate_Extrapolations()
        {
            FloatCurve c = Make30();
            c.AddKey(0, 0, CurveInterpolation.Linear, TangentMode.User);
            c.AddKey(30, 10, CurveInterpolation.Linear, TangentMode.User);
            c.SetKey(c.Keys[0] with { OutSlope = 10, InSlope = 10 }); // 値/秒
            c.SetKey(c.Keys[1] with { OutSlope = 10, InSlope = 10 });

            Assert.Equal(0, c.Evaluate(-30));
            Assert.Equal(10, c.Evaluate(60));

            c.PreExtrapolation = CurveExtrapolation.Linear;
            c.PostExtrapolation = CurveExtrapolation.Linear;
            Assert.Equal(-10, c.Evaluate(-30), 5); // -1 秒 × 10
            Assert.Equal(20, c.Evaluate(60), 5);

            c.PostExtrapolation = CurveExtrapolation.Cycle;
            Assert.Equal(5, c.Evaluate(45), 5);  // 45 → 15
            Assert.Equal(0, c.Evaluate(60), 5);  // 60 → 0

            c.PostExtrapolation = CurveExtrapolation.CycleWithOffset;
            Assert.Equal(15, c.Evaluate(45), 5); // 5 + 1 周 × 10
            Assert.Equal(20, c.Evaluate(60), 5);

            c.PostExtrapolation = CurveExtrapolation.Oscillate;
            Assert.Equal(5, c.Evaluate(45), 5);  // 45 → 15
            Assert.Equal(0, c.Evaluate(60), 5);  // 60 → 0(折り返し)
            Assert.Equal(5, c.Evaluate(75), 5);  // 75 → 15

            c.PreExtrapolation = CurveExtrapolation.Oscillate;
            Assert.Equal(5, c.Evaluate(-15), 5);
        }

        [Fact]
        public void AutoTangent_Monotone_NoOvershoot_AtPlateau()
        {
            FloatCurve c = Make30();
            c.AddKey(0, 0);
            c.AddKey(30, 10);
            c.AddKey(60, 10);   // 平坦区間
            c.AddKey(90, 0);
            // 割線の符号が変わる中間キーは傾き 0
            Assert.Equal(0, c.Keys[1].OutSlope);
            Assert.Equal(0, c.Keys[2].InSlope);
            // 平坦区間で 10 を飛び越えない
            for (int t = 30; t <= 60; t++)
            {
                Assert.InRange(c.Evaluate(t), 9.999, 10.001);
            }
            // 上りの区間でも [0,10] を出ない
            for (int t = 0; t <= 30; t++)
            {
                Assert.InRange(c.Evaluate(t), -0.001, 10.001);
            }
        }

        [Fact]
        public void AutoTangent_Smooth_CanOvershoot_AndFlatEndpoints()
        {
            FloatCurve c = Make30();
            c.AddKey(0, 0, tangentMode: TangentMode.AutoSmooth);
            c.AddKey(30, 10, tangentMode: TangentMode.AutoSmooth);
            c.AddKey(60, 10, tangentMode: TangentMode.AutoSmooth);
            c.AddKey(90, 0, tangentMode: TangentMode.AutoSmooth);
            // 中間キーは前後を結ぶ割線 = 30..90 の (0-0)/2s = 0 ではなく 0..60 の (10-0)/2s = 5
            Assert.Equal(5, c.Keys[1].OutSlope, 4);
            Assert.Equal(-5, c.Keys[2].OutSlope, 4);
            // 平坦区間でわずかに飛び越える(滑らか優先の性質)
            Assert.True(c.Evaluate(45) > 10);

            var f = Make30();
            f.AddKey(0, 0, tangentMode: TangentMode.Flat);
            f.AddKey(30, 10, tangentMode: TangentMode.Flat);
            Assert.Equal(0, f.Keys[0].OutSlope);
            Assert.Equal(0, f.Keys[1].InSlope);
        }

        [Fact]
        public void AutoTangent_RecomputesNeighbors_OnEdit_UserIsPreserved()
        {
            FloatCurve c = Make30();
            uint a = c.AddKey(0, 0);
            uint b = c.AddKey(30, 10);
            uint u = c.AddKey(60, 20, tangentMode: TangentMode.User);
            c.SetKey(c.Keys[2].WithSlopes(3, 3));
            float bOut = c.Keys[1].OutSlope;

            // b の右隣(User)を動かす → b の Auto 傾きが変わる、User の傾きは保たれる
            c.SetKey(c.Keys[2].WithValue(-20));
            Assert.NotEqual(bOut, c.Keys[1].OutSlope);
            Assert.Equal(3, c.Keys[2].InSlope);
            Assert.Equal(3, c.Keys[2].OutSlope);

            // User は入/出連動、Broken は独立
            c.SetKey(c.Keys[2] with { InSlope = 1, OutSlope = 2 });
            Assert.Equal(2, c.Keys[2].InSlope);
            c.SetKey(c.Keys[2] with { TangentMode = TangentMode.Broken, InSlope = 1, OutSlope = 2 });
            Assert.Equal(1, c.Keys[2].InSlope);
            Assert.Equal(2, c.Keys[2].OutSlope);
            _ = a; _ = b; _ = u;
        }

        [Fact]
        public void StepOnly_ForcesConstant()
        {
            var c = new FloatCurve(TimeRate.Fps30, isStepOnly: true);
            uint id = c.AddKey(0, 1, CurveInterpolation.Cubic);
            c.AddKey(30, 0, CurveInterpolation.Linear);
            Assert.All(c.Keys, k => Assert.Equal(CurveInterpolation.Constant, k.Interpolation));
            Assert.Equal(1, c.Evaluate(15));
            c.TryGetKey(id, out CurveKey k0);
            c.SetKey(k0 with { Interpolation = CurveInterpolation.Cubic });
            Assert.Equal(CurveInterpolation.Constant, c.Keys[0].Interpolation);
        }

        [Fact]
        public void Changed_ReportsBeforeAfter_AndNeighborRecompute()
        {
            FloatCurve c = Make30();
            var log = new List<CurveChange>();
            c.AddKey(0, 0);
            c.AddKey(60, 0);
            c.Changed += ch => log.Add(ch);

            uint mid = c.AddKey(30, 10);
            Assert.Equal(CurveChangeKind.KeyAdded, log[0].Kind);
            Assert.Equal(mid, log[0].After!.Value.Id);
            Assert.Null(log[0].Before);
            // 両隣(Auto)の再計算通知
            Assert.Equal(2, log.Count(x => x.Kind == CurveChangeKind.KeyChanged));

            log.Clear();
            c.TryGetKey(mid, out CurveKey km);
            c.SetKey(km.WithValue(20));
            CurveChange main = log.First(x => x.KeyId == mid);
            Assert.Equal(10, main.Before!.Value.Value);
            Assert.Equal(20, main.After!.Value.Value);

            log.Clear();
            c.RemoveKey(mid);
            Assert.Equal(CurveChangeKind.KeyRemoved, log[0].Kind);
            Assert.Equal(20, log[0].Before!.Value.Value);
            Assert.False(c.RemoveKey(mid));

            log.Clear();
            c.PostExtrapolation = CurveExtrapolation.Cycle;
            Assert.Equal(CurveChangeKind.Reset, log.Single().Kind);
        }

        [Fact]
        public void Load_PreservesIds_ContinuesNumbering_RecomputesAuto()
        {
            FloatCurve c = Make30();
            c.Load(new[]
            {
                new CurveKey(7, 30, 10, CurveInterpolation.Cubic, TangentMode.Auto, 99, 99),
                new CurveKey(3, 0, 0, CurveInterpolation.Cubic, TangentMode.User, 2, 2),
                new CurveKey(9, 0, 5, CurveInterpolation.Cubic, TangentMode.User, 1, 1), // 同 tick → 後勝ち
            }, CurveExtrapolation.Linear, CurveExtrapolation.Cycle);
            Assert.Equal(new uint[] { 9, 7 }, c.Keys.Select(k => k.Id));
            Assert.NotEqual(99, c.Keys[1].InSlope); // Auto は再計算
            Assert.Equal(1, c.Keys[0].InSlope);     // User は保持
            Assert.Equal(10u, c.AddKey(60, 0));      // 最大 Id 9 の次
            Assert.Equal(CurveExtrapolation.Linear, c.PreExtrapolation);
            Assert.Equal(CurveExtrapolation.Cycle, c.PostExtrapolation);
        }

        [Fact]
        public void Rate_Change_KeepsValuePerSecondSlopes_ChangesShape()
        {
            FloatCurve c = Make30();
            c.AddKey(0, 0, tangentMode: TangentMode.User);
            c.AddKey(30, 0, tangentMode: TangentMode.User);
            c.SetKey(c.Keys[0].WithSlopes(10, 10));
            float at30 = c.Evaluate(15);
            c.Rate = TimeRate.Fps60; // 同じ tick 区間が半分の秒数 → 接線の効きが半分
            Assert.Equal(10, c.Keys[0].OutSlope);
            Assert.Equal(at30 / 2, c.Evaluate(15), 4);
        }

        [Fact]
        public void Cook_EvaluatesIdentically_WithHintProgression()
        {
            FloatCurve c = new(TimeRate.Ntsc);
            var rnd = new Random(1234);
            for (int i = 0; i < 40; i++)
            {
                var interp = (CurveInterpolation)(i % 3);
                var mode = (TangentMode)(rnd.Next(5));
                uint id = c.AddKey(rnd.Next(0, 2000), (float)(rnd.NextDouble() * 200 - 100), interp, mode);
                if (mode is TangentMode.User or TangentMode.Broken)
                {
                    c.TryGetKey(id, out CurveKey k);
                    c.SetKey(k.WithSlopes((float)rnd.NextDouble() * 50 - 25, (float)rnd.NextDouble() * 50 - 25));
                }
            }
            c.PreExtrapolation = CurveExtrapolation.Oscillate;
            c.PostExtrapolation = CurveExtrapolation.CycleWithOffset;
            CookedFloatCurve cooked = c.Cook();
            Assert.Equal(c.Keys.Count, cooked.Count);

            int hint = -1;
            for (double t = -500; t <= 3000; t += 0.37)
            {
                float a = c.Evaluate(t);
                float b = cooked.Evaluate(t, ref hint);
                Assert.Equal(a, b, 4);
            }
            // ランダムアクセスでも同じ
            for (int i = 0; i < 200; i++)
            {
                double t = rnd.NextDouble() * 4000 - 1000;
                Assert.Equal(c.Evaluate(t), cooked.Evaluate(t), 4);
            }
        }

        [Fact]
        public void Cooked_RejectsUnsortedTicks()
        {
            Assert.Throws<ArgumentException>(() => new CookedFloatCurve(TimeRate.Fps30,
                new long[] { 0, 0 }, new float[2], new float[2], new float[2], new CurveInterpolation[2],
                CurveExtrapolation.Constant, CurveExtrapolation.Constant));
        }

        [Fact]
        public void FindSegment_WithHint()
        {
            long[] ticks = { 0, 10, 20, 30 };
            Assert.Equal(-1, CurveMath.FindSegment(ticks, -1));
            Assert.Equal(0, CurveMath.FindSegment(ticks, 0));
            Assert.Equal(0, CurveMath.FindSegment(ticks, 9.9));
            Assert.Equal(1, CurveMath.FindSegment(ticks, 10));
            Assert.Equal(2, CurveMath.FindSegment(ticks, 25, hint: 1)); // 前進 1
            Assert.Equal(1, CurveMath.FindSegment(ticks, 15, hint: 1)); // 同区間
            Assert.Equal(3, CurveMath.FindSegment(ticks, 30));
            Assert.Equal(3, CurveMath.FindSegment(ticks, 99, hint: 0));
            Assert.Equal(-1, CurveMath.FindSegment(Array.Empty<long>(), 5));
        }

        [Fact]
        public void CurveSet_Channels_Union_And_Evaluate()
        {
            var set = new CurveSet(CurveSetKind.Vector3, TimeRate.Fps30);
            Assert.Equal(3, set.Channels.Count);
            Assert.Equal("Z", set.NameOf(2));
            set.AddKeys(0, new float[] { 0, 0, 0 }, CurveInterpolation.Linear, TangentMode.Flat);
            set.AddKeys(30, new float[] { 1, 2, 3 }, CurveInterpolation.Linear, TangentMode.Flat);
            set[0].AddKey(60, 5, CurveInterpolation.Linear); // X だけ余分なキー
            Assert.Equal(new long[] { 0, 30, 60 }, set.UnionKeyTicks());
            Assert.Equal((0L, 60L), set.KeyRange());

            Span<float> v = stackalloc float[3];
            set.Evaluate(15, v);
            Assert.Equal(0.5f, v[0], 5);
            Assert.Equal(1f, v[1], 5);
            Assert.Equal(1.5f, v[2], 5);

            var b = new CurveSet(CurveSetKind.Bool, TimeRate.Fps30);
            Assert.True(b[0].IsStepOnly);
            var col = new CurveSet(CurveSetKind.Color, TimeRate.Fps30);
            Assert.Equal("A", col.NameOf(3));
            Assert.Null(col.KeyRange());
        }
    }
}
