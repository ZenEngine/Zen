using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;
using ZenEditor.Controls.Tracks;

namespace ZenEditor.Tests
{
    /// <summary>
    /// TrackAreaState をピクセル座標だけで駆動する: 行配置とスクロール、ヒットテスト、キー/区間/まとめキーの移動と取消、
    /// 区間端リサイズと隣への詰め、矩形選択、削除/ナッジ/挿入、コピペ、分割/トリム、全体表示。
    /// 1000×240px、時間 0..100 tick(10px/tick)、行高 24(行 i の中心 y = 12 + 24i)。
    /// </summary>
    public class TrackAreaStateTests
    {
        private sealed class Fixture
        {
            public TrackAreaState S = null!;
            public TrackRow Cuts = null!, Hero = null!, Transform = null!, Events = null!, Vis = null!;
            public SectionChannel CutCh = null!, VisCh = null!;
            public EventKeyChannel EventCh = null!;
            public CurveSet Set = null!;
        }

        private static Fixture Make()
        {
            var time = new TimeViewport { PixelWidth = 1000 };
            time.SetRange(0, 100);
            var s = new TrackAreaState(time) { PixelHeight = 240 };
            var f = new Fixture { S = s };
            f.CutCh = new SectionChannel();
            f.CutCh.AddSection(0, 40, "A");
            f.CutCh.AddSection(40, 70, "B");
            f.Cuts = new TrackRow("Cuts", sections: f.CutCh);
            s.Rows.Add(f.Cuts);

            f.Set = new CurveSet(CurveSetKind.Vector3, TimeRate.Fps30);
            f.Set.AddKeys(10, new float[] { 0, 0, 0 });
            f.Set.AddKeys(50, new float[] { 1, 1, 1 });
            f.EventCh = new EventKeyChannel();
            f.EventCh.AddKey(50, "hit");
            f.EventCh.AddKey(80, "end");
            f.VisCh = new SectionChannel();
            f.VisCh.AddSection(20, 60);
            f.Hero = new TrackRow("Hero");
            f.Transform = new TrackRow("Transform", keys: new CurveKeyChannel(f.Set));
            f.Events = new TrackRow("Events", keys: f.EventCh);
            f.Vis = new TrackRow("Visibility", sections: f.VisCh);
            f.Hero.Children.Add(f.Transform);
            f.Hero.Children.Add(f.Events);
            f.Hero.Children.Add(f.Vis);
            s.Rows.Add(f.Hero);
            return f;
        }

        // 行: 0 Cuts(y12) / 1 Hero(y36) / 2 Transform(y60) / 3 Events(y84) / 4 Visibility(y108)

        [Fact]
        public void Layout_FlattensExpandedRows_CollapseHides_ScrollClamps()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            Assert.Equal(5, s.VisibleRows.Count);
            Assert.Equal(120, s.ContentHeight);
            Assert.Equal(1, s.VisibleRows[2].Depth);
            Assert.Equal(48, s.VisibleRows[2].Y);
            f.Hero.IsExpanded = false;
            Assert.Equal(2, s.VisibleRows.Count);
            f.Hero.IsExpanded = true;
            // 内容 120 < 240 なのでスクロールできない
            s.VerticalOffset = 50;
            Assert.Equal(0, s.VerticalOffset);
            s.PixelHeight = 100;
            s.VerticalOffset = 50;
            Assert.Equal(20, s.VerticalOffset);
            Assert.Same(f.Transform, s.RowAt(30)!.Value.Row); // 30 + 20 = 50 → Transform(48..72)
        }

        [Fact]
        public void HitTest_Key_SummaryKey_SectionEdges_Body_Row()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            TrackHit h = s.HitTest(500, 84);
            Assert.Equal(TrackHitKind.Key, h.Kind);
            Assert.Same(f.Events, h.Row);
            Assert.Equal(50, h.Tick);

            h = s.HitTest(102, 36); // Hero = まとめキー(10, 50, 80)
            Assert.Equal(TrackHitKind.SummaryKey, h.Kind);
            Assert.Equal(10, h.Id);

            Assert.Equal(TrackHitKind.SectionStart, s.HitTest(402, 12).Kind);
            Assert.Equal("B", f.CutCh.Sections.First(x => x.Id == s.HitTest(402, 12).Id).Label);
            Assert.Equal(TrackHitKind.SectionEnd, s.HitTest(398, 12).Kind);
            Assert.Equal("A", f.CutCh.Sections.First(x => x.Id == s.HitTest(398, 12).Id).Label);
            Assert.Equal(TrackHitKind.SectionEnd, s.HitTest(698, 12).Kind);
            h = s.HitTest(550, 12);
            Assert.Equal(TrackHitKind.SectionBody, h.Kind);
            Assert.Equal("B", f.CutCh.Sections.First(x => x.Id == h.Id).Label);
            h = s.HitTest(900, 12);
            Assert.Equal(TrackHitKind.Row, h.Kind);
            Assert.Equal(90, h.Tick);
            Assert.True(s.HitTest(500, 200).IsNone);
        }

        [Fact]
        public void DragKey_SnapsAndCommits_WithEditBracket_EscapeRestores()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            int started = 0, ended = 0;
            bool? cancelled = null;
            s.EditStarted += () => started++;
            s.EditEnded += c => { ended++; cancelled = c; };
            uint id = f.EventCh.Keys[1].Id; // 80
            Assert.True(s.PointerDown(800, 84, EditModifiers.None));
            Assert.True(s.IsSelected(new TrackItemRef(f.Events, TrackItemKind.Key, id)));
            s.PointerMove(853, 84);
            Assert.Equal(TrackGesture.MoveItems, s.Gesture);
            f.EventCh.TryGetKey(id, out TrackKey k);
            Assert.Equal(85, k.Tick);
            s.PointerUp(853, 84);
            Assert.Equal((1, 1, false), (started, ended, cancelled));

            s.PointerDown(853, 84, EditModifiers.None);
            s.PointerMove(700, 84);
            f.EventCh.TryGetKey(id, out k);
            Assert.Equal(70, k.Tick);
            s.Cancel();
            f.EventCh.TryGetKey(id, out k);
            Assert.Equal(85, k.Tick);
            Assert.Equal((2, 2, true), (started, ended, cancelled));
            Assert.Equal(TrackGesture.None, s.Gesture);
        }

        [Fact]
        public void DragKey_OntoUnselectedKey_StaysPut_ThenContinues()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            uint hit = f.EventCh.Keys[0].Id; // 50
            s.PointerDown(500, 84, EditModifiers.None);
            s.PointerMove(800, 84); // 80 には未選択キー → 動かない
            f.EventCh.TryGetKey(hit, out TrackKey k);
            Assert.Equal(50, k.Tick);
            Assert.Equal(2, f.EventCh.Keys.Count);
            s.PointerMove(810, 84); // 81 なら動く
            f.EventCh.TryGetKey(hit, out k);
            Assert.Equal(81, k.Tick);
            s.PointerUp(810, 84);
        }

        [Fact]
        public void ResizeSectionEnd_ClampedByNeighbor_AndStartKeepsMinLength()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            uint a = f.CutCh.Sections[0].Id;
            s.PointerDown(398, 12, EditModifiers.None); // 共有境界(40)の左側 = A の終端
            s.PointerMove(600, 12); // B(40..70)があるので 40 のまま
            Assert.Equal(TrackGesture.ResizeSectionEnd, s.Gesture);
            f.CutCh.TryGetSection(a, out TrackSection sa);
            Assert.Equal(40, sa.End);
            s.PointerMove(300, 12);
            f.CutCh.TryGetSection(a, out sa);
            Assert.Equal((0, 30), (sa.Start, sa.End));
            s.PointerUp(300, 12);

            s.PointerDown(2, 12, EditModifiers.None); // A の開始(0)
            s.PointerMove(500, 12);
            f.CutCh.TryGetSection(a, out sa);
            Assert.Equal((29, 30), (sa.Start, sa.End));
            s.Cancel();
            f.CutCh.TryGetSection(a, out sa);
            Assert.Equal((0, 30), (sa.Start, sa.End));
        }

        [Fact]
        public void MoveAdjacentSections_Together_LeadingOneMovesFirst()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            s.SelectAll(); // Cuts の A, B を含む
            var refs = s.Selection.Where(r => r.Row == f.Cuts).ToList();
            s.SelectMany(refs);
            s.PointerDown(200, 12, EditModifiers.Shift); // A の上(加算 = 選択維持)
            s.PointerMove(300, 12);
            Assert.Equal((10, 50), (f.CutCh.Sections[0].Start, f.CutCh.Sections[0].End));
            Assert.Equal((50, 80), (f.CutCh.Sections[1].Start, f.CutCh.Sections[1].End));
            s.PointerMove(100, 12);
            Assert.Equal((-10, 30), (f.CutCh.Sections[0].Start, f.CutCh.Sections[0].End));
            Assert.Equal((30, 60), (f.CutCh.Sections[1].Start, f.CutCh.Sections[1].End));
            s.PointerUp(100, 12);
        }

        [Fact]
        public void SummaryKey_MovesAllDescendantKeysAtTick_SelectionFollows()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            // Hero のまとめキー 50 = Transform(3 カーブ) + Events("hit")
            s.PointerDown(500, 36, EditModifiers.None);
            s.PointerMove(600, 36);
            s.PointerUp(600, 36);
            Assert.All(f.Set.Channels, c => Assert.Contains(c.Keys, k => k.Tick == 60));
            Assert.Contains(f.EventCh.Keys, k => k.Tick == 60 && k.Label == "hit");
            Assert.Equal(new long[] { 10, 60, 80 }, s.SummaryTicks(f.Hero));
            Assert.True(s.IsSelected(new TrackItemRef(f.Hero, TrackItemKind.SummaryKey, 60)));
            Assert.False(s.IsSelected(new TrackItemRef(f.Hero, TrackItemKind.SummaryKey, 50)));
            // 区間(Visibility)は動かない
            Assert.Equal((20, 60), (f.VisCh.Sections[0].Start, f.VisCh.Sections[0].End));
        }

        [Fact]
        public void BoxSelect_KeysByCenter_SectionsByOverlap_ShiftAdds()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            s.PointerDown(450, 50, EditModifiers.None); // Transform..Visibility の空白から
            s.PointerMove(650, 115);
            Assert.NotNull(s.SelectionBox);
            s.PointerUp(650, 115);
            // Transform 50, Events 50, Visibility(20..60 は 45..65 と重なる)
            Assert.Equal(3, s.Selection.Count);
            Assert.Contains(s.Selection, r => r.Row == f.Vis && r.Kind == TrackItemKind.Section);
            Assert.DoesNotContain(s.Selection, r => r.Row == f.Events && r.Id == f.EventCh.Keys[1].Id);

            s.PointerDown(750, 78, EditModifiers.Shift);
            s.PointerMove(850, 90);
            s.PointerUp(850, 90);
            Assert.Equal(4, s.Selection.Count);
        }

        [Fact]
        public void Delete_Nudge_InsertAtTick_ByRowSelection()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            s.Select(new TrackItemRef(f.Events, TrackItemKind.Key, f.EventCh.Keys[1].Id));
            s.NudgeSelected(-5);
            Assert.Equal(75, f.EventCh.Keys[1].Tick);
            Assert.Equal(1, s.DeleteSelected());
            Assert.Single(f.EventCh.Keys);
            Assert.False(s.HasSelection);

            s.SelectRow(f.Hero);
            Assert.Equal(1, s.InsertKeysAtTick(30)); // まとめ行 → 子孫のキー列全部
            Assert.Contains(f.EventCh.Keys, k => k.Tick == 30);
            Assert.All(f.Set.Channels, c => Assert.Contains(c.Keys, k => k.Tick == 30));
            Assert.True(s.IsSelected(new TrackItemRef(f.Hero, TrackItemKind.SummaryKey, 30)));

            f.Events.IsLocked = true;
            s.SelectRow(f.Events);
            Assert.Equal(0, s.InsertKeysAtTick(90));
        }

        [Fact]
        public void CopyPaste_RelativeTicks_IntoSameRows_OrTargetRow()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            s.SelectMany(new[]
            {
                new TrackItemRef(f.Events, TrackItemKind.Key, f.EventCh.Keys[0].Id),   // 50 "hit"
                new TrackItemRef(f.Vis, TrackItemKind.Section, f.VisCh.Sections[0].Id), // 20..60
            });
            TrackClipboard clip = s.CopySelected();
            Assert.Equal(20, clip.OriginTick);
            Assert.Equal(2, clip.Items.Count);
            Assert.Equal(0, clip.Items[0].Tick);
            Assert.Equal(30, clip.Items[1].Tick);

            // 起点 70: 区間(相対 0)は Visibility の 70..110 へ(既存 20..60 と重ならない)、キー(相対 30)は Events の 100 へ
            Assert.Equal(2, s.Paste(clip, 70));
            Assert.Equal(2, s.Selection.Count);
            Assert.Contains(f.EventCh.Keys, k => k.Tick == 100 && k.Label == "hit");
            Assert.Contains(f.VisCh.Sections, x => x.Start == 70 && x.End == 110);

            // 1 行分のクリップボードは別の行へも貼れる
            s.Select(new TrackItemRef(f.Events, TrackItemKind.Key, f.EventCh.Keys[0].Id));
            TrackClipboard one = s.CopySelected();
            var other = new TrackRow("Other", keys: new EventKeyChannel());
            s.Rows.Add(other);
            Assert.Equal(1, s.Paste(one, 5, other));
            Assert.Equal(5, other.Keys!.Keys[0].Tick);
        }

        [Fact]
        public void Split_Trim_Sections_AtPlayhead()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            uint b = f.CutCh.Sections[1].Id; // 40..70
            s.Select(new TrackItemRef(f.Cuts, TrackItemKind.Section, b));
            Assert.Equal(1, s.SplitSelectedSectionsAt(55));
            Assert.Equal(3, f.CutCh.Sections.Count);
            Assert.Equal((40, 55), (f.CutCh.Sections[1].Start, f.CutCh.Sections[1].End));
            Assert.Equal((55, 70), (f.CutCh.Sections[2].Start, f.CutCh.Sections[2].End));
            Assert.Equal("B", f.CutCh.Sections[2].Label);
            Assert.Equal(2, s.Selection.Count);

            s.Select(new TrackItemRef(f.Cuts, TrackItemKind.Section, f.CutCh.Sections[0].Id)); // A 0..40
            Assert.Equal(1, s.TrimSelectedSectionsTo(10, trimStart: true));
            Assert.Equal((10, 40), (f.CutCh.Sections[0].Start, f.CutCh.Sections[0].End));
            Assert.Equal(1, s.TrimSelectedSectionsTo(30, trimStart: false));
            Assert.Equal((10, 30), (f.CutCh.Sections[0].Start, f.CutCh.Sections[0].End));
            Assert.Equal(0, s.TrimSelectedSectionsTo(90, trimStart: false)); // 外側は無視
        }

        [Fact]
        public void FrameAll_CoversKeysAndSections_RowsChangedPrunesSelection()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            s.Time.SetRange(200, 300);
            Assert.True(s.FrameAll());
            Assert.True(s.Time.ViewStart <= 0 && s.Time.ViewEnd >= 80);

            s.Select(new TrackItemRef(f.Events, TrackItemKind.Key, f.EventCh.Keys[0].Id));
            f.Hero.Children.Remove(f.Events);
            Assert.False(s.HasSelection);
            Assert.Equal(4, s.VisibleRows.Count);
        }

        [Fact]
        public void CtrlClick_TogglesWithoutDrag_PlainClickOnMultiSelection_Reduces()
        {
            Fixture f = Make();
            TrackAreaState s = f.S;
            var k0 = new TrackItemRef(f.Events, TrackItemKind.Key, f.EventCh.Keys[0].Id);
            var k1 = new TrackItemRef(f.Events, TrackItemKind.Key, f.EventCh.Keys[1].Id);
            s.SelectMany(new[] { k0, k1 });
            Assert.False(s.PointerDown(500, 84, EditModifiers.Control)); // トグルで外れた → ジェスチャ無し
            Assert.False(s.IsSelected(k0));
            Assert.Equal(TrackGesture.None, s.Gesture);

            s.SelectMany(new[] { k0, k1 });
            Assert.True(s.PointerDown(500, 84, EditModifiers.None));
            s.PointerUp(500, 84);
            Assert.Equal(new[] { k0 }, s.Selection);
        }
    }
}
