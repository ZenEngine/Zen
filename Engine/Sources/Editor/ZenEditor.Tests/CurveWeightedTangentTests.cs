using System.Linq;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;
using ZenEditor.Curve;
using ZenEditor.CurveEditor.Document;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 重み付きタンジェント: 評価(区間長 1/3 = 重み無しと同形・端点保持・時間方向の単調性)、編集モデルと cook 表現の一致、
    /// カーブエディタの切り替え/ハンドルドラッグ、資産ドキュメントの往復。
    /// </summary>
    public class CurveWeightedTangentTests
    {
        private static readonly TimeRate Rate1000 = new(1000, 1);

        [Fact]
        public void WeightedThirdOfSegment_EqualsHermite()
        {
            for (double u = 0; u <= 1.0; u += 0.05)
            {
                float hermite = CurveMath.EvaluateSegment(CurveInterpolation.Cubic, 0, 2, 1, -1, 0.9, u);
                float weighted = CurveMath.EvaluateWeightedSegment(0, 2, 0.3, 1, -1, 0.3, 0.9, u);
                Assert.Equal(hermite, weighted, 5);
            }
        }

        [Fact]
        public void Weighted_KeepsEndpoints_AndIsMonotoneInTimeEvenWhenOverlong()
        {
            Assert.Equal(0f, CurveMath.EvaluateWeightedSegment(0, 0, 0.9, 1, 0, double.NaN, 1, 0));
            Assert.Equal(1f, CurveMath.EvaluateWeightedSegment(0, 0, 0.9, 1, 0, double.NaN, 1, 1));
            // 出側を長く = 始値に長く留まる。
            Assert.True(CurveMath.EvaluateWeightedSegment(0, 0, 0.9, 1, 0, double.NaN, 1, 0.3)
                < CurveMath.EvaluateSegment(CurveInterpolation.Cubic, 0, 0, 1, 0, 1, 0.3));
            float prev = -1;
            for (double u = 0; u <= 1.0; u += 0.01)
            {
                float v = CurveMath.EvaluateWeightedSegment(0, 0, 50, 1, 0, 50, 1, u); // 区間長で頭打ち
                Assert.True(v >= prev, $"u={u}");
                prev = v;
            }
        }

        [Fact]
        public void EditModel_AndCooked_AgreeWithWeights()
        {
            var curve = new FloatCurve(Rate1000) { SupportsWeightedTangents = true };
            uint k0 = curve.AddKey(0, 0, tangentMode: TangentMode.User);
            curve.AddKey(400, 1, CurveInterpolation.Linear);
            curve.TryGetKey(k0, out CurveKey key);
            curve.SetKey(key with { OutSlope = 2, Weights = TangentWeight.Out, OutWeight = 0.3f });
            CookedFloatCurve cooked = curve.Cook();
            foreach (double tick in new[] { 0.0, 50, 100, 200, 333, 399.9 })
            {
                Assert.Equal(cooked.Evaluate(tick), curve.Evaluate(tick));
            }
            // 重みを外すとエルミートに戻る。
            curve.TryGetKey(k0, out key);
            curve.SetKey(key with { Weights = TangentWeight.None });
            Assert.Equal(CurveMath.EvaluateSegment(CurveInterpolation.Cubic, 0, 2, 1, curve.Keys[1].InSlope, 0.4, 0.5), curve.Evaluate(200), 6);
        }

        private static (CurveEditorState State, FloatCurve Curve) MakeEditor(bool supportsWeights)
        {
            var time = new TimeViewport { Rate = Rate1000 };
            time.PixelWidth = 1000;
            time.SetRange(0, 1000);
            var state = new CurveEditorState(time);
            state.Values.PixelHeight = 500;
            state.Values.SetRange(-1, 2);
            var curve = new FloatCurve(Rate1000) { SupportsWeightedTangents = supportsWeights };
            curve.AddKey(0, 0, tangentMode: TangentMode.User);
            curve.AddKey(600, 1, tangentMode: TangentMode.User);
            curve.AddKey(900, 0, tangentMode: TangentMode.User);
            state.AddTrack(curve, "V");
            return (state, curve);
        }

        [Fact]
        public void ToggleWeighted_InitializesThirdOfSegment_SoShapeIsUnchanged()
        {
            (CurveEditorState state, FloatCurve curve) = MakeEditor(supportsWeights: true);
            float before = curve.Evaluate(300);
            state.Select(new KeyRef(0, curve.Keys[1].Id));
            Assert.True(state.CanWeightSelected);
            Assert.False(state.SelectedWeightedState);

            int started = 0;
            state.EditStarted += () => started++;
            state.SetWeightedOfSelected(true);
            Assert.Equal(1, started);
            CurveKey k = curve.Keys[1];
            Assert.Equal(TangentWeight.Both, k.Weights);
            Assert.Equal(0.6f / 3, k.InWeight, 6);  // 前の区間 0.6 秒
            Assert.Equal(0.3f / 3, k.OutWeight, 6); // 次の区間 0.3 秒
            Assert.Equal(before, curve.Evaluate(300), 5);
            Assert.True(state.SelectedWeightedState);

            state.SetWeightedOfSelected(false);
            Assert.Equal(TangentWeight.None, curve.Keys[1].Weights);
        }

        [Fact]
        public void UnsupportedModel_CannotWeight()
        {
            (CurveEditorState state, FloatCurve curve) = MakeEditor(supportsWeights: false);
            state.Select(new KeyRef(0, curve.Keys[1].Id));
            Assert.False(state.CanWeightSelected);
            state.SetWeightedOfSelected(true);
            Assert.Equal(TangentWeight.None, curve.Keys[1].Weights);
        }

        [Fact]
        public void WeightedHandle_LengthIsWeight_AndDragSetsWeight()
        {
            (CurveEditorState state, FloatCurve curve) = MakeEditor(supportsWeights: true);
            state.Select(new KeyRef(0, curve.Keys[0].Id));
            state.SetWeightedOfSelected(true);
            CurveKey k0 = curve.Keys[0];
            (double dx, _) = state.HandleOffsetOf(0, k0, isIn: false);
            Assert.Equal(k0.OutWeight * state.PixelsPerSecond, dx, 6); // 水平長 = 重み(秒)× px/秒

            // 出側ハンドルの先端をつまんで右へ伸ばす → 重みが増える(傾きは同じ高さを保つ方向なら維持)。
            (double kx, double ky) = state.KeyToPixel(0, k0);
            (double hx, double hy) = state.HandleOffsetOf(0, k0, isIn: false);
            Assert.True(state.PointerDown(kx + hx, ky + hy, EditModifiers.None));
            state.PointerMove(kx + 400, ky + hy * (400 / hx));
            state.PointerUp(kx + 400, ky + hy * (400 / hx));
            CurveKey after = curve.Keys[0];
            Assert.Equal(0.4f, after.OutWeight, 3);
            Assert.Equal(k0.OutSlope, after.OutSlope, 3);
        }

        [Fact]
        public void Document_RoundTripsWeights()
        {
            CurveFloatAsset asset = CurveFloatAsset.CreateDefault();
            CurveAssetKey first = asset.Channels[0].Keys[0];
            first.TangentMode = CurveAssetTangentMode.User; // 傾き 0 のまま(Auto だと割線 = 直線に戻る)
            first.InSlope = first.OutSlope = 0;
            first.Weights = CurveAssetTangentWeight.Out;
            first.OutWeight = 0.5f;
            var doc = new CurveAssetDocument(asset);
            Assert.True(doc.Channels[0].SupportsWeightedTangents);
            CurveKey k = doc.Channels[0].Keys[0];
            Assert.Equal(TangentWeight.Out, k.Weights);
            Assert.Equal(0.5f, k.OutWeight);
            doc.Capture();
            Assert.Equal(CurveAssetTangentWeight.Out, doc.Asset.Channels[0].Keys[0].Weights);
            Assert.Equal(0.5f, doc.Asset.Channels[0].Keys[0].OutWeight);
            float inSlope = doc.Channels[0].Keys[1].InSlope;
            Assert.Equal(CurveMath.EvaluateWeightedSegment(0, 0, 0.5, 1, inSlope, double.NaN, 1, 0.5), doc.Evaluate(0, 0.5));
            Assert.NotEqual(CurveMath.EvaluateSegment(CurveInterpolation.Cubic, 0, 0, 1, inSlope, 1, 0.5), doc.Evaluate(0, 0.5));
        }
    }
}
