using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Tracks;
using ZenEditor.Sequence;
using ZenEditor.SequenceEditor.Document;

namespace ZenEditor.Tests
{
    /// <summary>
    /// SequenceDocument(編集表現 ↔ トラック/カーブ状態の写し): 行ツリーの構築、チャンネル編集の書き戻し(Capture)、
    /// ジェスチャ/構造操作ごとの EditCommitted(スナップショット前後)と Restore、フォーカス行のカーブ束、カメラ/クリップ差し替え。
    /// </summary>
    public class SequenceDocumentTests
    {
        private static SequenceDocument Make(out SequenceBinding hero, out SequenceBinding cam)
        {
            SequenceAsset asset = SequenceAssetTests.MakeSample(out hero, out cam);
            var doc = new SequenceDocument(asset);
            doc.Time.PixelWidth = 1200;
            doc.Time.SetRange(0, 120);
            doc.Tracks.PixelHeight = 400;
            return doc;
        }

        private static TrackRow Row(SequenceDocument doc, Func<TrackRow, bool> pred) => doc.Tracks.AllRows().First(pred);

        [Fact]
        public void Rebuild_BuildsRowsPerBindingAndTrack()
        {
            SequenceDocument doc = Make(out SequenceBinding hero, out _);
            IReadOnlyList<TrackRow> roots = doc.Tracks.Rows;
            Assert.Equal("Camera Cuts", roots[0].Name);
            Assert.Equal(2, roots[0].Sections!.Sections.Count);
            Assert.Equal("Events", roots[1].Name); // シーケンス全体
            Assert.Equal(new[] { "Hero", "Cam", "Fx" }, roots.Skip(2).Select(r => r.Name));
            TrackRow heroRow = roots[2];
            Assert.Equal(new[] { "Transform", "PointLightComponent._intensity", "Animation", "Events", "Visibility" }, heroRow.Children.Select(r => r.Name));
            Assert.True(heroRow.ShowsSummaryKeys);
            Assert.Equal(new long[] { 0, 10, 20, 30 }, doc.Tracks.SummaryTicks(heroRow));
            Assert.Same(hero, ((BindingRowTag)heroRow.Tag!).Binding);
            Assert.Equal(30u, doc.Time.Rate.Numerator);
            Assert.Equal(120, doc.Time.ContentEnd);
        }

        [Fact]
        public void Capture_WritesChannelEditsBackToAsset()
        {
            SequenceDocument doc = Make(out SequenceBinding hero, out _);
            TrackRow events = Row(doc, r => r.Tag is EventsRowTag { Binding: { } b } && b.Id == hero.Id);
            events.Keys!.AddKey(45, "Jump");
            TrackRow vis = Row(doc, r => r.Tag is VisibilityRowTag);
            vis.Sections!.SetSectionRange(vis.Sections.Sections[0].Id, 5, 50);
            TrackRow transform = Row(doc, r => r.Tag is CurveRowTag { Transform: not null });
            var curves = (CurveRowTag)transform.Tag!;
            curves.Curves[1].AddKey(60, 3.5f);

            doc.Capture();
            Assert.Contains(doc.Asset.EventTracks.First(t => t.Binding == hero.Id).Keys, k => k.Tick == 45 && k.Name == "Jump");
            Assert.Equal((5L, 50L), (doc.Asset.VisibilityTracks[0].Sections[0].Start, doc.Asset.VisibilityTracks[0].Sections[0].End));
            Assert.Contains(doc.Asset.TransformTracks[0].Channels[1].Keys, k => k.Tick == 60 && k.Value == 3.5f);
        }

        [Fact]
        public void Gesture_CommitsEditWithSnapshots_RestoreUndoes()
        {
            SequenceDocument doc = Make(out SequenceBinding hero, out _);
            var edits = new List<SequenceEdit>();
            doc.EditCommitted += edits.Add;
            TrackRow events = Row(doc, r => r.Tag is EventsRowTag { Binding: { } b } && b.Id == hero.Id);
            double y = doc.Tracks.RowCenterY(events)!.Value;
            // "Step"(20) を 40 へドラッグ(10px/tick)
            Assert.True(doc.Tracks.PointerDown(200, y, EditModifiers.None));
            doc.Tracks.PointerMove(400, y);
            doc.Tracks.PointerUp(400, y);
            Assert.Single(edits);
            Assert.Equal("Edit tracks", edits[0].Label);
            Assert.Equal(40, doc.Asset.EventTracks.First(t => t.Binding == hero.Id).Keys[0].Tick);

            doc.Restore(edits[0].Before);
            Assert.Equal(20, doc.Asset.EventTracks.First(t => t.Binding == hero.Id).Keys[0].Tick);
            TrackRow rebuilt = Row(doc, r => r.Tag is EventsRowTag { Binding: { } b } && b.Id == hero.Id);
            Assert.Equal(20, rebuilt.Keys!.Keys[0].Tick);
            doc.Restore(edits[0].After);
            Assert.Equal(40, doc.Asset.EventTracks.First(t => t.Binding == hero.Id).Keys[0].Tick);

            // 動かさずに離す = 変化なし → 編集は積まれない
            doc.Tracks.PointerDown(400, y, EditModifiers.None);
            doc.Tracks.PointerUp(400, y);
            Assert.Single(edits);
        }

        [Fact]
        public void Mutate_AddsTracksAndBindings_RemovesRows()
        {
            SequenceDocument doc = Make(out SequenceBinding hero, out SequenceBinding cam);
            var edits = new List<SequenceEdit>();
            doc.EditCommitted += edits.Add;

            doc.AddTransformTrack(cam);
            Assert.Contains(doc.Asset.TransformTracks, t => t.Binding == cam.Id);
            doc.AddTransformTrack(cam); // 二重追加しない
            Assert.Single(edits);
            doc.AddPropertyTrack(cam, "CameraComponent", "_fieldOfView", SequenceValueKind.Float);
            Assert.Equal(1, doc.Asset.PropertyTracks.Count(t => t.Binding == cam.Id));
            TrackRow camRow = doc.Tracks.Rows.First(r => r.Tag is BindingRowTag { Binding: { } b } && b.Id == cam.Id);
            Assert.Equal(new[] { "Transform", "CameraComponent._fieldOfView" }, camRow.Children.Select(r => r.Name));

            SequenceBinding added = doc.AddPossessable("Lamp", Guid.Empty, 42);
            Assert.NotEqual(Guid.Empty, added.BindingGuid);
            Assert.Equal(4, doc.Asset.Bindings.Count);

            TrackRow fov = camRow.Children[1];
            Assert.True(doc.RemoveRow(fov));
            Assert.DoesNotContain(doc.Asset.PropertyTracks, t => t.Binding == cam.Id);
            doc.RemoveBinding(hero);
            Assert.DoesNotContain(doc.Asset.Bindings, b => b.Id == hero.Id);
            Assert.DoesNotContain(doc.Asset.TransformTracks, t => t.Binding == hero.Id);
            Assert.Equal(5, edits.Count); // transform / property / binding / remove track / remove binding
        }

        [Fact]
        public void FocusedRow_LoadsCurvesIntoCurveEditor()
        {
            SequenceDocument doc = Make(out _, out _);
            TrackRow transform = Row(doc, r => r.Tag is CurveGroupRowTag);
            doc.Tracks.SelectRow(transform);
            Assert.Equal(9, doc.Curves.Tracks.Count);
            Assert.Equal("Location.X", doc.Curves.Tracks[0].Name);
            Assert.Same(((CurveGroupRowTag)transform.Tag!).Curves[0], doc.Curves.Tracks[0].Model);
            doc.Tracks.SelectRow(doc.Tracks.Rows[0]);
            Assert.Empty(doc.Curves.Tracks);
        }

        [Fact]
        public void SetCameraAndClip_OnSelectedSections()
        {
            SequenceDocument doc = Make(out SequenceBinding hero, out SequenceBinding cam);
            TrackRow cuts = doc.Tracks.Rows[0];
            doc.Tracks.Select(new TrackItemRef(cuts, TrackItemKind.Section, cuts.Sections!.Sections[0].Id));
            Assert.Equal(1, doc.SetCameraOfSelectedCuts(hero));
            Assert.Equal("Hero", cuts.Sections.Sections[0].Label);
            doc.Capture();
            Assert.Equal(hero.Id, doc.Asset.CameraCuts[0].Binding);
            Assert.Equal(cam.Id, doc.Asset.CameraCuts[1].Binding);

            TrackRow anim = Row(doc, r => r.Tag is AnimClipRowTag);
            doc.Tracks.Select(new TrackItemRef(anim, TrackItemKind.Section, anim.Sections!.Sections[0].Id));
            Assert.Equal(1, doc.SetClipOfSelectedSections(new AssetId(5, 6)));
            doc.Capture();
            Assert.Equal(new AssetId(5, 6), doc.Asset.AnimClipTracks[0].Sections[0].Clip);
            Assert.Equal(1.5f, doc.Asset.AnimClipTracks[0].Sections[0].Rate); // 他の欄は保持
        }

        [Fact]
        public void Snapshot_SameAs_DetectsNoChange()
        {
            SequenceDocument doc = Make(out _, out _);
            SequenceSnapshot a = doc.Snapshot();
            SequenceSnapshot b = doc.Snapshot();
            Assert.True(a.SameAs(b));
            doc.Asset.Duration = 200;
            Assert.False(doc.Snapshot().SameAs(a));
            doc.Restore(a);
            Assert.Equal(120, doc.Asset.Duration);
        }
    }
}
