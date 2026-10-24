using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Tests
{
    /// <summary>
    /// どの DCC にもある編集操作: 軸ロック(Shift ドラッグ)、コピー/カット/ペースト、再生ヘッド位置へのキー挿入、
    /// 値スナップ、正規化表示、時間/値スケール。CurveEditorState をピクセル座標だけで駆動する。
    /// </summary>
    public class CurveEditorDccOpsTests
    {
        // 1000×500px、時間 0..100 tick(10px/tick)、値 -10..+10(25px/値)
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
        public void AxisLock_Shift_ConstrainsToDominantAxis_ReleaseUnlocks()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(20, 0);
            s.PointerDown(200, 250, EditModifiers.None);
            // 最初に横へ大きく動かしてから Shift → 時間軸ロック(縦の動きは無視)
            s.PointerMove(260, 240, EditModifiers.Shift);
            Assert.Equal(DragAxisLock.Time, s.AxisLock);
            c.TryGetKey(a, out CurveKey k);
            Assert.Equal(26, k.Tick);
            Assert.Equal(0, k.Value);
            s.PointerMove(260, 150, EditModifiers.Shift); // 縦に動かしても値は変わらない
            c.TryGetKey(a, out k);
            Assert.Equal(0, k.Value);
            // Shift を離すと解除され、両軸が効く
            s.PointerMove(260, 150, EditModifiers.None);
            Assert.Equal(DragAxisLock.None, s.AxisLock);
            c.TryGetKey(a, out k);
            Assert.Equal(4, k.Value, 4);
            s.PointerUp(260, 150);

            // 縦優勢なら値軸ロック(tick は据え置き)
            s.PointerDown(260, 150, EditModifiers.None);
            s.PointerMove(265, 50, EditModifiers.Shift);
            Assert.Equal(DragAxisLock.Value, s.AxisLock);
            c.TryGetKey(a, out k);
            Assert.Equal(26, k.Tick);
            Assert.Equal(8, k.Value, 4);
            s.PointerUp(265, 50);
        }

        [Fact]
        public void CopyPaste_RelativeToFirstKey_PreservesTangents_SelectsPasted()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint a = c.AddKey(10, 1, CurveInterpolation.Linear, TangentMode.User);
            uint b = c.AddKey(20, 2, CurveInterpolation.Cubic, TangentMode.Broken);
            c.SetKey(c.Keys[1].WithSlopes(3, -3));
            c.AddKey(90, 0);
            s.Select(new KeyRef(0, a));
            s.Select(new KeyRef(0, b), additive: true);

            CurveClipboard clip = s.CopySelected();
            Assert.Equal(2, clip.Keys.Count);
            Assert.Equal(10, clip.OriginTick);
            Assert.Equal(3, c.Keys.Count); // コピーはモデルを変えない

            int n = s.Paste(clip, 50);
            Assert.Equal(2, n);
            Assert.Equal(new long[] { 10, 20, 50, 60, 90 }, c.Keys.Select(k => k.Tick));
            CurveKey p0 = c.Keys[2], p1 = c.Keys[3];
            Assert.Equal(CurveInterpolation.Linear, p0.Interpolation);
            Assert.Equal(TangentMode.Broken, p1.TangentMode);
            Assert.Equal(3, p1.InSlope);
            Assert.Equal(-3, p1.OutSlope);
            Assert.Equal(2, s.Selection.Count);
            Assert.True(s.IsSelected(new KeyRef(0, p0.Id)));

            // 同 tick への貼り付けは置換
            s.Paste(clip, 90);
            Assert.Equal(new long[] { 10, 20, 50, 60, 90, 100 }, c.Keys.Select(k => k.Tick));
            Assert.Equal(1, c.Keys[4].Value);

            // カット = コピー + 削除。空選択のコピーは空
            s.Select(new KeyRef(0, c.Keys[5].Id));
            CurveClipboard cut = s.CutSelected();
            Assert.Single(cut.Keys);
            Assert.Equal(5, c.Keys.Count);
            s.ClearSelection();
            Assert.True(s.CopySelected().IsEmpty);
            Assert.Equal(0, s.Paste(s.CopySelected(), 0));
        }

        [Fact]
        public void Paste_SkipsMissingCurveIndex_AndUneditableTracks()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            var c2 = new FloatCurve(TimeRate.Fps30);
            s.AddTrack(c2, "B", 1);
            c2.AddKey(5, 7);
            s.Select(new KeyRef(1, c2.Keys[0].Id));
            CurveClipboard clip = s.CopySelected();

            s.Tracks[1].IsEditable = false;
            Assert.Equal(0, s.Paste(clip, 30));
            s.Tracks[1].IsEditable = true;
            Assert.Equal(1, s.Paste(clip, 30));
            Assert.Equal(new long[] { 5, 30 }, c2.Keys.Select(k => k.Tick));
            Assert.Empty(c.Keys);
        }

        [Fact]
        public void InsertKeysAtTick_UsesCurveValue_TargetsSelectedCurvesOrAll()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            var c2 = new FloatCurve(TimeRate.Fps30);
            s.AddTrack(c2, "B", 1);
            c.AddKey(0, 0, CurveInterpolation.Linear);
            c.AddKey(100, 10, CurveInterpolation.Linear);

            // 選択なし → 表示中の全カーブ(空カーブは 0)
            Assert.Equal(2, s.InsertKeysAtTick(50));
            Assert.Equal(5, c.Keys[1].Value, 4);
            Assert.Equal(0, c2.Keys[0].Value);
            Assert.Equal(2, s.Selection.Count);

            // 選択があるカーブだけ
            s.Select(new KeyRef(0, c.Keys[1].Id));
            Assert.Equal(1, s.InsertKeysAtTick(75));
            Assert.Equal(4, c.Keys.Count);
            Assert.Single(c2.Keys);
        }

        [Fact]
        public void ValueSnap_AppliesToDrag_Nudge_AddKeyAt_NotToNumericInput()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            s.ValueSnapStep = 0.5;
            uint a = c.AddKey(20, 0);
            s.PointerDown(200, 250, EditModifiers.None);
            s.PointerMove(200, 230); // +0.8 値 → 1.0
            c.TryGetKey(a, out CurveKey k);
            Assert.Equal(1, k.Value, 4);
            s.PointerUp(200, 230);

            s.NudgeSelected(0, 0.3); // 1.3 → 1.5
            c.TryGetKey(a, out k);
            Assert.Equal(1.5, k.Value, 4);

            s.SetSelectedValue(1.23); // 数値入力はそのまま
            c.TryGetKey(a, out k);
            Assert.Equal(1.23f, k.Value);

            KeyRef? added = s.AddKeyAt(0, 500, 233); // 0.68 → 0.5
            Assert.NotNull(added);
            s.TryGetKey(added!.Value, out k);
            Assert.Equal(0.5, k.Value, 4);
        }

        [Fact]
        public void Normalized_MapsEachCurveToUnitRange_DragStaysInModelUnits()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            var big = new FloatCurve(TimeRate.Fps30);
            s.AddTrack(big, "Big", 1);
            c.AddKey(0, 0);
            c.AddKey(100, 1);
            big.AddKey(0, 0);
            big.AddKey(100, 1000);

            s.IsNormalized = true;
            Assert.True(s.IsNormalized);
            Assert.Equal(0, s.ToDisplay(1, 0), 9);
            Assert.Equal(1, s.ToDisplay(1, 1000), 9);
            Assert.Equal(0.5, s.ToDisplay(0, 0.5), 9);
            Assert.Equal(500, s.FromDisplay(1, 0.5), 9);
            // 両カーブの末尾キーは同じ画面位置に重なる
            Assert.Equal(s.KeyToPixel(0, c.Keys[1]).Y, s.KeyToPixel(1, big.Keys[1]).Y, 6);
            Assert.InRange(s.Values.Min, -0.1, 0);
            Assert.InRange(s.Values.Max, 1, 1.1);

            // 正規化表示のままドラッグしても、モデル値は元の単位で動く(表示 0.1 = 100)
            uint id = big.Keys[1].Id;
            (double kx, double ky) = s.KeyToPixel(1, big.Keys[1]);
            double ppv = s.Values.PixelsPerValue;
            s.PointerDown(kx, ky, EditModifiers.None);
            s.PointerMove(kx, ky + 0.1 * ppv); // 表示で 0.1 下げる
            big.TryGetKey(id, out CurveKey k);
            Assert.Equal(900, k.Value, 2);
            // ジェスチャ中は値域を固定するので、写像は動かない
            Assert.Equal(1, s.ToDisplay(1, 1000), 9);
            s.PointerUp(kx, ky + 0.1 * ppv);
            // 終了後に値域が更新される(900 が新しい上端)
            Assert.Equal(1, s.ToDisplay(1, 900), 9);

            // 平坦なカーブは 0.5 に置く
            var flat = new FloatCurve(TimeRate.Fps30);
            s.AddTrack(flat, "Flat", 2);
            flat.AddKey(0, 3);
            flat.AddKey(50, 3);
            Assert.Equal(0.5, s.ToDisplay(2, 3), 9);

            s.IsNormalized = false;
            Assert.Equal(1000, s.FromDisplay(1, 1000), 9);
        }

        [Fact]
        public void Normalized_HandleSlopeRoundtrip_UsesDisplayScale()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            c.AddKey(0, 0, tangentMode: TangentMode.User);
            c.AddKey(100, 1000, tangentMode: TangentMode.User);
            s.IsNormalized = true;
            (double dx, double dy) = s.HandleOffset(0, 300); // 300 値/秒
            Assert.Equal(300, s.SlopeFromHandle(0, 0, 0, dx, dy, isIn: false), 3);
        }

        [Fact]
        public void ScaleSelected_Time_And_Value_AboutPivot()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            c.AddKey(10, 1, tangentMode: TangentMode.User);
            c.AddKey(20, 2, tangentMode: TangentMode.User);
            c.AddKey(40, 4, tangentMode: TangentMode.User);
            c.SetKey(c.Keys[1].WithSlopes(2, 2));
            s.SelectAll();
            int started = 0;
            s.EditStarted += () => started++;

            s.ScaleSelected(2, 1, pivotTick: 0, pivotValue: 0); // 時間 2 倍
            Assert.Equal(new long[] { 20, 40, 80 }, c.Keys.Select(k => k.Tick));
            Assert.Equal(1, c.Keys[1].OutSlope, 4); // 時間 2 倍 → 傾き半分

            s.ScaleSelected(0.5, 3, pivotTick: 80, pivotValue: 0); // 縮小(ピボット = 末尾)+ 値 3 倍
            Assert.Equal(new long[] { 50, 60, 80 }, c.Keys.Select(k => k.Tick));
            Assert.Equal(new float[] { 3, 6, 12 }, c.Keys.Select(k => k.Value));
            Assert.Equal(2, started); // 2 回の操作 = 2 セッション

            // 縮小で同 tick に潰れるなら何もしない(キーを消さない)
            s.SelectAll();
            Assert.False(s.ScaleSelected(0.01, 1, pivotTick: 80, pivotValue: 0));
            Assert.Equal(3, c.Keys.Count);
        }

        [Fact]
        public void SelectMany_And_ClipboardOrder()
        {
            (CurveEditorState s, FloatCurve c) = Make();
            uint z = c.AddKey(30, 0);
            uint a = c.AddKey(10, 0);
            s.SelectMany(new[] { new KeyRef(0, z), new KeyRef(0, a) });
            List<long> ticks = s.CopySelected().Keys.Select(p => p.Key.Tick).ToList();
            Assert.Equal(new long[] { 10, 30 }, ticks); // tick 昇順で保持
        }
    }
}
