using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Tests
{
    /// <summary>
    /// CurveEditorState(UI 非依存の編集状態)と ValueAxis。写像・ヒットテスト・キー移動/ハンドル編集/矩形選択の
    /// ジェスチャ・取消・編集セッションの括り・衝突回避を、ピクセル座標だけで駆動して検証する。
    /// </summary>
    public class CurveEditorStateTests
    {
        // 1000×500px、時間 0..100 tick(10px/tick、30fps → 300px/秒)、値 -10..+10(25px/値)
        private static (CurveEditorState S, FloatCurve C) Make()
        {
            var time = new TimeViewport { PixelWidth = 1000 };
            time.SetRange(0, 100);
            var s = new CurveEditorState(time);
            s.Values.PixelHeight = 500;
            s.Values.SetRange(-10, 10);
            var c = new FloatCurve(TimeRate.Fps30);
            s.AddTrack(c, "A");
            return (s, c);
        }

        [Fact]
        public void ValueAxis_Mapping_Zoom_Pan_Frame()
        {
            var v = new ValueAxis { PixelHeight = 500 };
            v.SetRange(-10, 10);
            Assert.Equal(250, v.ValueToPixel(0), 9);
            Assert.Equal(0, v.ValueToPixel(10), 9);   // 上が最大
            Assert.Equal(-10, v.PixelToValue(500), 9);

            double pivot = v.PixelToValue(100);
            v.ZoomAt(100, 2);
            Assert.Equal(10, v.Range, 9);
            Assert.Equal(pivot, v.PixelToValue(100), 9);

            v.Pan(50); // 範囲が大きい値の側へ(= 内容は画面の下へ)
            Assert.Equal(pivot + 1, v.PixelToValue(100), 9);

            v.FrameRange(3, 3, 0); // 0 幅 → ±1
            Assert.Equal(2, v.Min, 9);
            Assert.Equal(4, v.Max, 9);

            v.PixelHeight = 250; // 初回以降: 拡大率保持
            Assert.Equal(2, v.Min, 9);
            Assert.Equal(3, v.Max, 9);
        }

        [Fact]
        public void ValueAxis_Ticks_125Series_WithLabels()
        {
            var v = new ValueAxis { PixelHeight = 500 };
            v.SetRange(-10, 10); // 25px/値 → 40px = 1.6 値 → 2
            List<ValueTick> ticks = v.ComputeTicks(40);
            Assert.Equal(11, ticks.Count);
            Assert.Equal("-10", ticks[0].Label);
            Assert.Equal("0", ticks[5].Label);
            v.SetRange(0, 0.1); // 0.02 値 → 0.02 → 小数 2 桁
            Assert.Contains(v.ComputeTicks(40), t => t.Label == "0.02");
        }

        [Fact]
        public void HandleOffset_And_SlopeFromHandle_Roundtrip()
        {
            (CurveEditorState s, _) = Make();
            // 300px/秒、25px/値: 傾き 12 値/秒 = 画面で dy/dx = -1(45°)
            (double dx, double dy) = s.HandleOffset(0, 12);
            Assert.Equal(-dx, dy, 6);
            Assert.Equal(s.HandleLength, Math.Sqrt(dx * dx + dy * dy), 6);
            Assert.Equal(12, s.SlopeFromHandle(0, 100, 100, 100 + dx, 100 + dy, isIn: false), 4);
            Assert.Equal(12, s.SlopeFromHandle(0, 100, 100, 100 - dx, 100 - dy, isIn: true), 4);
            // 真上/キーの後ろへ引いても画面角度は MaxHandleAngleDegrees で頭打ち(300px/秒・25px/値: 画面傾き 1 = 12 値/秒)
            double capped = Math.Tan(s.MaxHandleAngleDegrees * Math.PI / 180) * 12;
            Assert.Equal(capped, s.SlopeFromHandle(0, 100, 100, 100, 0, false), 2);
            Assert.Equal(capped, s.SlopeFromHandle(0, 100, 100, 50, 0, false), 2);
            Assert.Equal(-capped, s.SlopeFromHandle(0, 100, 100, 100, 200, false), 2);
            Assert.Equal(capped, s.SlopeFromHandle(0, 100, 100, 100, 200, isIn: true), 2);
        }

        [Fact]
        public void HitTest_Priority_Handle_Key_Curve()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(20, 0, tangentMode: TangentMode.Flat);
            uint b = c.AddKey(60, 0, tangentMode: TangentMode.Flat);
            // 未選択: ハンドルは無い。キー a は (200,250)
            Assert.Equal(CurveHitKind.Key, s.HitTest(203, 252).Kind);
            Assert.Equal(CurveHitKind.None, s.HitTest(200, 300).Kind);
            Assert.Equal(CurveHitKind.Curve, s.HitTest(400, 252).Kind); // 線上(値 0)
            Assert.Equal(CurveHitKind.None, s.HitTest(400, 270).Kind);

            s.Select(new KeyRef(0, a));
            Assert.True(s.ShowsHandles(0, c.Keys[0], out bool showIn, out bool showOut));
            Assert.False(showIn);  // 最初のキーに入側は無い
            Assert.True(showOut);
            CurveHit h = s.HitTest(200 + s.HandleLength, 250); // Flat → 水平右
            Assert.Equal(CurveHitKind.OutHandle, h.Kind);
            Assert.Equal(a, h.Key.KeyId);
            _ = b;
        }

        [Fact]
        public void DragKeys_MovesSelection_SnapsTick_BracketsEdit()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(20, 0);
            uint b = c.AddKey(60, 5);
            int started = 0; var ended = new List<bool>();
            s.EditStarted += () => started++;
            s.EditEnded += cancelled => ended.Add(cancelled);

            Assert.True(s.PointerDown(200, 250, EditModifiers.None)); // a
            Assert.Equal(CurveGesture.DragKeys, s.Gesture);
            Assert.True(s.IsSelected(new KeyRef(0, a)));
            s.PointerMove(201, 250); // しきい値未満 → まだ編集開始しない
            Assert.Equal(0, started);
            s.PointerMove(254, 200); // +5.4 tick → 5、+2 値
            Assert.Equal(1, started);
            c.TryGetKey(a, out CurveKey ka);
            Assert.Equal(25, ka.Tick);
            Assert.Equal(2, ka.Value, 4);
            s.PointerUp(254, 200);
            Assert.Equal(CurveGesture.None, s.Gesture);
            Assert.Equal(new[] { false }, ended);
            c.TryGetKey(b, out CurveKey kb);
            Assert.Equal(60, kb.Tick); // 未選択は動かない
        }

        [Fact]
        public void DragKeys_DoesNotSwallowUnselectedKey_OnCollision()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(20, 0);
            uint b = c.AddKey(30, 5);
            s.PointerDown(200, 250, EditModifiers.None); // a
            s.PointerMove(300, 250); // 30 tick = b の位置
            Assert.Equal(2, c.Keys.Count);
            Assert.True(c.TryGetKey(b, out _));
            c.TryGetKey(a, out CurveKey ka);
            Assert.Equal(20, ka.Tick); // 据え置き
            s.PointerMove(350, 250); // 通り越せば移動する
            c.TryGetKey(a, out ka);
            Assert.Equal(35, ka.Tick);
            s.PointerUp(350, 250);
            Assert.Equal(new long[] { 30, 35 }, c.Keys.Select(k => k.Tick));
        }

        [Fact]
        public void DragKeys_MultiSelection_KeepsRelativeOrder()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(10, 0);
            uint b = c.AddKey(20, 0);
            uint d = c.AddKey(30, 0);
            s.SelectAll();
            s.PointerDown(100, 250, EditModifiers.None); // a(全選択のまま)
            Assert.Equal(3, s.Selection.Count);
            s.PointerMove(150, 250); // +5
            Assert.Equal(new long[] { 15, 25, 35 }, c.Keys.Select(k => k.Tick));
            Assert.Equal(new[] { a, b, d }, c.Keys.Select(k => k.Id));
            s.PointerMove(-20, 250); // -12 → 全部負側へ(順序維持)
            Assert.Equal(new long[] { -2, 8, 18 }, c.Keys.Select(k => k.Tick));
            s.PointerUp(-20, 250);
        }

        [Fact]
        public void Cancel_RestoresSnapshot_AndReportsCancelled()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(20, 0);
            var ended = new List<bool>();
            s.EditEnded += x => ended.Add(x);
            s.PointerDown(200, 250, EditModifiers.None);
            s.PointerMove(300, 100);
            c.TryGetKey(a, out CurveKey moved);
            Assert.Equal(30, moved.Tick);
            s.Cancel();
            c.TryGetKey(a, out CurveKey back);
            Assert.Equal(20, back.Tick);
            Assert.Equal(0, back.Value);
            Assert.Equal(new[] { true }, ended);
            Assert.Equal(CurveGesture.None, s.Gesture);
        }

        [Fact]
        public void DragHandle_SetsSlope_SwitchesAutoToUser_BrokenIsIndependent()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(20, 0);
            uint b = c.AddKey(60, 0);
            s.Select(new KeyRef(0, b));
            c.TryGetKey(b, out CurveKey kb);
            (double kx, double ky) = s.KeyToPixel(0, kb); // (600,250)
            (double dx, double dy) = s.HandleOffset(0, kb.InSlope); // Auto: 0 → 水平

            Assert.True(s.PointerDown(kx - dx, ky - dy, EditModifiers.None)); // 入側ハンドル
            Assert.Equal(CurveGesture.DragHandle, s.Gesture);
            // 45° 上向き(左下→キー)= 傾き +12
            s.PointerMove(kx - 40, ky + 40);
            s.PointerUp(kx - 40, ky + 40);
            c.TryGetKey(b, out kb);
            Assert.Equal(TangentMode.User, kb.TangentMode);
            Assert.Equal(12, kb.InSlope, 3);
            Assert.Equal(12, kb.OutSlope, 3); // User は連動

            s.SetTangentModeOfSelected(TangentMode.Broken);
            c.TryGetKey(b, out kb);
            (dx, dy) = s.HandleOffset(0, kb.InSlope);
            s.PointerDown(kx - dx, ky - dy, EditModifiers.None);
            s.PointerMove(kx - 40, ky); // 水平 → 0
            s.PointerUp(kx - 40, ky);
            c.TryGetKey(b, out kb);
            Assert.Equal(0, kb.InSlope, 3);
            Assert.Equal(12, kb.OutSlope, 3); // 出側は保たれる
            _ = a;
        }

        [Fact]
        public void BoxSelect_And_ShiftAdditive_And_ClickEmptyClears()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(10, 0);
            uint b = c.AddKey(20, 5);
            uint d = c.AddKey(80, -5);
            int selChanged = 0;
            s.SelectionChanged += () => selChanged++;

            s.PointerDown(50, 50, EditModifiers.None);
            Assert.Equal(CurveGesture.BoxSelect, s.Gesture);
            s.PointerMove(250, 300);
            Assert.NotNull(s.SelectionBox);
            s.PointerUp(250, 300);
            Assert.Equal(new[] { a, b }.OrderBy(x => x), s.Selection.Select(r => r.KeyId).OrderBy(x => x));

            // Shift+矩形で d を加算
            s.PointerDown(700, 300, EditModifiers.Shift);
            s.PointerMove(900, 450);
            s.PointerUp(900, 450);
            Assert.Equal(3, s.Selection.Count);

            // Shift+クリックで b を外す
            s.PointerDown(200, 125, EditModifiers.Shift);
            s.PointerUp(200, 125);
            Assert.False(s.IsSelected(new KeyRef(0, b)));

            // 空クリックで全解除
            s.PointerDown(500, 400, EditModifiers.None);
            s.PointerUp(500, 400);
            Assert.False(s.HasSelection);
            Assert.True(selChanged >= 4);
        }

        [Fact]
        public void Delete_Interp_Nudge_AddKey_Frame()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(10, 0);
            uint b = c.AddKey(50, 5);
            int started = 0;
            s.EditStarted += () => started++;

            s.Select(new KeyRef(0, b));
            s.SetInterpolationOfSelected(CurveInterpolation.Linear);
            Assert.Equal(CurveInterpolation.Linear, c.Keys[1].Interpolation);
            s.NudgeSelected(1, 0.5);
            Assert.Equal(51, c.Keys[1].Tick);
            Assert.Equal(5.5, c.Keys[1].Value, 4);

            KeyRef? added = s.AddKeyOnCurve(0, 300); // 30 tick、カーブ値
            Assert.NotNull(added);
            Assert.True(s.IsSelected(added!.Value));
            Assert.Equal(3, c.Keys.Count);
            Assert.Equal(c.Evaluate(30), c.Keys[1].Value, 4);

            KeyRef? at = s.AddKeyAt(0, 700, 0); // 70 tick、値 +10
            Assert.Equal(10, c.Keys[^1].Value, 4);

            s.Select(added.Value);
            Assert.Equal(1, s.DeleteSelected());
            Assert.False(s.HasSelection);
            Assert.Equal(-1, c.IndexOf(added.Value.KeyId));
            Assert.Equal(5, started);

            Assert.True(s.FrameAll());
            Assert.True(s.Time.ViewStart < 10 && s.Time.ViewEnd > 70);
            Assert.True(s.Values.Min < 0 && s.Values.Max > 10);
            _ = a; _ = at;
        }

        [Fact]
        public void NumericSetters_Time_Value_Slopes_CommonValues_EditScope()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(10, 1);
            uint b = c.AddKey(50, 1);
            uint d = c.AddKey(80, 3, tangentMode: TangentMode.Broken);
            var events = new List<string>();
            s.EditStarted += () => events.Add("start");
            s.EditEnded += x => events.Add(x ? "cancel" : "end");

            // 選択なし → 全 null、setter は何もしない
            Assert.Equal((null, null, null, null, null), s.SelectedCommonValues());
            Assert.False(s.SetSelectedTime(5));
            s.SetSelectedValue(9);
            Assert.Empty(events);

            // 単一選択: 時刻・値・傾き
            s.Select(new KeyRef(0, a));
            Assert.True(s.SetSelectedTime(20));
            c.TryGetKey(a, out CurveKey ka);
            Assert.Equal(20, ka.Tick);
            s.SetSelectedValue(2.5);
            c.TryGetKey(a, out ka);
            Assert.Equal(2.5f, ka.Value);
            s.SetSelectedSlope(inSide: true, 4); // Auto → User 連動
            c.TryGetKey(a, out ka);
            Assert.Equal(TangentMode.User, ka.TangentMode);
            Assert.Equal(4, ka.InSlope);
            Assert.Equal(4, ka.OutSlope);
            Assert.Equal(new[] { "start", "end", "start", "end", "start", "end" }, events);

            // Broken は片側だけ
            s.Select(new KeyRef(0, d));
            s.SetSelectedSlope(inSide: false, -7);
            c.TryGetKey(d, out CurveKey kd);
            Assert.Equal(-7, kd.OutSlope);
            Assert.NotEqual(-7, kd.InSlope);

            // 複数選択: 時刻は不可、値は揃っていれば共通値・違えば null、値設定は全キーへ
            s.Select(new KeyRef(0, a));
            s.Select(new KeyRef(0, b), additive: true);
            Assert.False(s.SetSelectedTime(30));
            (long? tick, double? value, double? tin, _, TangentMode? mode) = s.SelectedCommonValues();
            Assert.Null(tick);
            Assert.Null(value);   // 2.5 と 1
            Assert.Null(tin);
            Assert.Null(mode);    // User と Auto
            s.SetSelectedValue(6);
            Assert.Equal(6, s.SelectedCommonValues().Value);
            c.TryGetKey(b, out CurveKey kb);
            Assert.Equal(6f, kb.Value);

            // 外側の編集スコープが 1 つに括る
            events.Clear();
            using (s.BeginEditScope())
            {
                s.SetSelectedValue(7);
                s.SetSelectedSlope(true, 1);
            }
            Assert.Equal(new[] { "start", "end" }, events);
        }

        [Fact]
        public void ModelRemoval_DropsSelection_MultiTrackHitOrder()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            var c2 = new FloatCurve(TimeRate.Fps30);
            s.AddTrack(c2, "B", 1);
            uint a = c.AddKey(20, 0);
            uint b2 = c2.AddKey(20, 0); // 同じ画面位置
            CurveHit h = s.HitTest(200, 250);
            Assert.Equal(1, h.Curve); // 後ろのトラックが手前
            Assert.Equal(b2, h.Key.KeyId);

            s.Select(new KeyRef(0, a), additive: true);
            s.Select(new KeyRef(1, b2), additive: true);
            c.RemoveKey(a); // 外部からの削除
            Assert.Single(s.Selection);
            Assert.True(s.IsSelected(new KeyRef(1, b2)));

            c.AddKey(20, 0); // track 0 に同位置のキーを戻す
            s.Tracks[1].IsEditable = false;
            Assert.Equal(0, s.HitTest(200, 250).Curve); // 編集不可は当たらない
        }
    }
}
