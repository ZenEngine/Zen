using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Tracks;
using ZenEditor.Sequence;
using ZenEditor.SequenceEditor.Document;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 編集側の抜けを埋めた操作: 再生範囲(ワークエリア)と目印の永続化 / Undo、バインディングの並べ替えと付け直し、
    /// バインディング行の解決状態、オートキー(レベル側の値変更 → 再生ヘッド位置のキー)。
    /// </summary>
    public class SequenceEditingOpsTests
    {
        private sealed class Context : ISequenceValueContext
        {
            public readonly HashSet<ulong> Entities = new() { 7 };
            public double[] Transform = { 10, 20, 30, 0, 0, 0, 1, 1, 1 };
            public double Intensity = 5;

            public SequenceBindingState ResolveBinding(SequenceBinding b) =>
                b.Kind == SequenceBindingKind.Spawnable ? SequenceBindingState.Found
                : Entities.Contains(b.EntityHint) ? SequenceBindingState.Found : SequenceBindingState.NotFound;

            public bool TryReadCurrentTransform(SequenceBinding b, out double[] values) { values = (double[])Transform.Clone(); return Entities.Contains(b.EntityHint); }

            public bool TryReadCurrent(SequenceBinding b, SequencePropertyTrack t, out double[] values) { values = new[] { Intensity }; return Entities.Contains(b.EntityHint); }

            public IReadOnlyList<SequenceEnumEntry>? EnumEntries(SequencePropertyTrack t) => null;
        }

        private static (SequenceDocument Doc, Context Ctx, SequenceBinding Hero) Make()
        {
            SequenceAsset asset = SequenceAssetTests.MakeSample(out SequenceBinding hero, out _);
            var ctx = new Context();
            var doc = new SequenceDocument(asset) { ValueContext = ctx };
            doc.Rebuild();
            return (doc, ctx, hero);
        }

        [Fact]
        public void PlaybackRange_AndMarks_PersistWithUndo()
        {
            (SequenceDocument doc, _, _) = Make();
            var edits = new List<SequenceEdit>();
            doc.EditCommitted += edits.Add;
            Assert.Equal((0L, 120L), doc.Asset.EffectivePlaybackRange);
            Assert.Equal((0L, 120L), (doc.Time.ContentStart!.Value, doc.Time.ContentEnd!.Value));

            doc.SetPlaybackRange(10, 90);
            Assert.Equal((10L, 90L), doc.Asset.EffectivePlaybackRange);
            Assert.Equal((10L, 90L), (doc.Time.ContentStart!.Value, doc.Time.ContentEnd!.Value));
            doc.SetPlaybackRange(10, 120); // 末尾 = 長さに追従(-1)
            Assert.Equal(-1, doc.Asset.PlaybackEnd);
            doc.Asset.Duration = 200;
            Assert.Equal((10L, 200L), doc.Asset.EffectivePlaybackRange);

            doc.ToggleMark(30);
            doc.ToggleMark(15);
            Assert.Equal(new long[] { 15, 30 }, doc.MarkedTicks);
            doc.ToggleMark(30);
            Assert.Equal(new long[] { 15 }, doc.MarkedTicks);
            Assert.Equal(5, edits.Count);

            doc.Restore(edits[0].Before);
            Assert.Equal((0L, 120L), doc.Asset.EffectivePlaybackRange);
            Assert.Empty(doc.MarkedTicks);
        }

        [Fact]
        public void MoveBinding_Reorders_AndRowsFollow()
        {
            (SequenceDocument doc, _, SequenceBinding hero) = Make();
            Assert.Equal("Hero", doc.Asset.Bindings[0].Name);
            doc.MoveBinding(hero, 2);
            Assert.Equal(new[] { "Cam", "Fx", "Hero" }, doc.Asset.Bindings.Select(b => b.Name));
            Assert.Equal(new[] { "Cam", "Fx", "Hero" }, doc.Tracks.Rows.Where(r => r.Tag is BindingRowTag).Select(r => r.Name));
        }

        [Fact]
        public void BindingStatus_WarnsWhenEntityMissing_RebindClears()
        {
            (SequenceDocument doc, Context ctx, SequenceBinding hero) = Make();
            TrackRow heroRow = doc.Tracks.Rows.First(r => r.Tag is BindingRowTag { Binding: { } b } && b.Id == hero.Id);
            TrackRow camRow = doc.Tracks.Rows.First(r => r.Name == "Cam");
            Assert.Equal(TrackRowStatus.Normal, heroRow.Status);   // EntityHint 7 はある
            Assert.Equal(TrackRowStatus.Warning, camRow.Status);   // EntityHint 0 = 無い
            Assert.Contains("エンティティ", camRow.StatusText);

            SequenceBinding cam = ((BindingRowTag)camRow.Tag!).Binding!;
            ctx.Entities.Add(42);
            doc.RebindToEntity(cam, 42, "CineCam");
            TrackRow rebound = doc.Tracks.Rows.First(r => r.Tag is BindingRowTag { Binding: { } b } && b.Id == cam.Id);
            Assert.Equal("CineCam", rebound.Name);
            Assert.Equal(TrackRowStatus.Normal, rebound.Status);
            Assert.Equal(cam.BindingGuid, ((BindingRowTag)rebound.Tag!).Binding!.BindingGuid); // Guid は保つ

        }

        [Fact]
        public void AutoKey_WritesKeysOnlyForChangedChannels()
        {
            (SequenceDocument doc, Context ctx, SequenceBinding hero) = Make();
            doc.Playhead = 45;
            TrackRow location = doc.Tracks.AllRows().First(r => r.Tag is CurveRowTag { Transform: not null, ChannelOffset: 0 });
            var tag = (CurveRowTag)location.Tag!;
            _ = doc.ChannelsOf(location, 45); // 現在値を一度見る(比較の基準)

            // X はキーあり(サンプル: 0→2)で 45 の評価値 ≠ 現在値 10 → X にキー。Y/Z はキー無しで前回値と同じ → 打たない。
            Assert.Equal(1, doc.AutoKeyFromLevel(7, "TransformComponent"));
            Assert.Contains(tag.Curves[0].Keys, k => k.Tick == 45 && Math.Abs(k.Value - 10) < 1e-4);
            Assert.Empty(tag.Curves[1].Keys);
            // 何も変わっていなければ打たない(X は評価値 = 現在値になった)
            Assert.Equal(0, doc.AutoKeyFromLevel(7, "TransformComponent"));
            // Y(キー無し)を 20 → 25: 前回値と違うので 45 にキー
            ctx.Transform[1] = 25;
            Assert.Equal(1, doc.AutoKeyFromLevel(7, "TransformComponent"));
            Assert.Single(tag.Curves[1].Keys);
            Assert.Equal((45L, 25f), (tag.Curves[1].Keys[0].Tick, tag.Curves[1].Keys[0].Value));
            // 別コンポーネント / 別エンティティは対象外
            Assert.Equal(0, doc.AutoKeyFromLevel(7, "LightComponent"));
            Assert.Equal(0, doc.AutoKeyFromLevel(99, "TransformComponent"));
        }

        [Fact]
        public void Snapshot_RoundTripsPlaybackRangeAndMarks()
        {
            SequenceAsset asset = SequenceAssetTests.MakeSample(out _, out _);
            asset.PlaybackStart = 5;
            asset.PlaybackEnd = 50;
            asset.MarkedFrames.Add(new SequenceMarkedFrame { Tick = 12, Label = "hit" });
            SequenceSnapshot snap = SequenceSnapshot.Take(asset);
            var other = new SequenceAsset();
            snap.ApplyTo(other);
            Assert.Equal((5L, 50L), other.EffectivePlaybackRange);
            Assert.Equal("hit", other.MarkedFrames[0].Label);
            Assert.True(snap.SameAs(SequenceSnapshot.Take(other)));
        }
    }
}
