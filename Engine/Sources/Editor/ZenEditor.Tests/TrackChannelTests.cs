using System.Linq;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;
using ZenEditor.Controls.Tracks;

namespace ZenEditor.Tests
{
    /// <summary>
    /// トラック領域のチャンネル実装: EventKeyChannel(同時刻共存・並び)、SectionChannel(重なり禁止の詰め・最小長)、
    /// CurveKeyChannel(カーブ束 → tick 集合の読み替え・Id の安定・全カーブ同時移動)。
    /// </summary>
    public class TrackChannelTests
    {
        [Fact]
        public void EventKeys_SortedByTick_SameTickCoexist_MoveResorts()
        {
            var ch = new EventKeyChannel();
            uint a = ch.AddKey(30, "a");
            uint b = ch.AddKey(10, "b");
            uint c = ch.AddKey(30, "c");
            Assert.Equal(new[] { b, a, c }, ch.Keys.Select(k => k.Id));
            Assert.True(ch.MoveKey(b, 40));
            Assert.Equal(new[] { a, c, b }, ch.Keys.Select(k => k.Id));
            int changes = 0;
            ch.Changed += _ => changes++;
            Assert.True(ch.RemoveKey(a));
            Assert.False(ch.RemoveKey(a));
            Assert.Equal(1, changes);
            Assert.Equal(2, ch.Keys.Count);
        }

        [Fact]
        public void Sections_NoOverlap_AddClampsIntoGap_OrFails()
        {
            var ch = new SectionChannel();
            uint a = ch.AddSection(0, 50, "A");
            uint b = ch.AddSection(80, 100, "B");
            Assert.NotEqual(0u, a);
            Assert.NotEqual(0u, b);
            // 40..90 を頼む → A の後ろ(50)から B の手前(80)へ詰まる
            uint c = ch.AddSection(40, 90, "C");
            ch.TryGetSection(c, out TrackSection sc);
            Assert.Equal((50, 80), (sc.Start, sc.End));
            // 隙間が無い
            Assert.Equal(0u, ch.AddSection(10, 20));
            Assert.Equal(new[] { "A", "C", "B" }, ch.Sections.Select(s => s.Label));
        }

        [Fact]
        public void Sections_NoOverlap_MoveAndResize_ClampToNeighbors_KeepMinLength()
        {
            var ch = new SectionChannel();
            uint a = ch.AddSection(0, 30);
            uint b = ch.AddSection(40, 60);
            uint c = ch.AddSection(80, 100);
            // B を右へ 50 → C の手前(80-20=60)で止まる
            ch.MoveSection(b, 90);
            ch.TryGetSection(b, out TrackSection sb);
            Assert.Equal((60, 80), (sb.Start, sb.End));
            // B を左へ大きく → A の後ろ(30)で止まる
            ch.MoveSection(b, -100);
            ch.TryGetSection(b, out sb);
            Assert.Equal((30, 50), (sb.Start, sb.End));
            // 終端を C の中まで伸ばす → 80 で止まる
            ch.SetSectionRange(b, 30, 95);
            ch.TryGetSection(b, out sb);
            Assert.Equal((30, 80), (sb.Start, sb.End));
            // 開始を終端の向こうへ → 最小長 1 を保って終端の手前
            ch.SetSectionRange(b, 200, 80);
            ch.TryGetSection(b, out sb);
            Assert.Equal((79, 80), (sb.Start, sb.End));
            Assert.Equal(new[] { a, b, c }, ch.Sections.Select(s => s.Id));
        }

        [Fact]
        public void Sections_OverlapAllowed_MovesFreely()
        {
            var ch = new SectionChannel(allowOverlap: true);
            uint a = ch.AddSection(0, 30);
            uint b = ch.AddSection(40, 60);
            ch.MoveSection(b, 10);
            ch.TryGetSection(b, out TrackSection sb);
            Assert.Equal((10, 30), (sb.Start, sb.End));
            Assert.Equal(new[] { a, b }, ch.Sections.Select(s => s.Id)); // 同じ開始なら挿入順
        }

        [Fact]
        public void CurveKeys_UnionOfTicks_StableIds_MoveAllCurves()
        {
            var set = new CurveSet(CurveSetKind.Vector3, TimeRate.Fps30);
            set.AddKeys(0, new float[] { 0, 0, 0 });
            set.AddKeys(30, new float[] { 1, 2, 3 });
            set[0].AddKey(45, 5); // X だけのキー
            var ch = new CurveKeyChannel(set);
            Assert.Equal(new long[] { 0, 30, 45 }, ch.Keys.Select(k => k.Tick));
            uint id30 = ch.Keys[1].Id;

            // カーブ側の編集(値変更)で再構築しても Id は保たれる
            set[1].SetKey(set[1].Keys[1].WithValue(9));
            Assert.Equal(id30, ch.Keys[1].Id);

            // 移動 = その tick の全カーブキーが動き、Id も付いてくる
            Assert.True(ch.MoveKey(id30, 60));
            Assert.Equal(new long[] { 0, 45, 60 }, ch.Keys.Select(k => k.Tick));
            Assert.Equal(id30, ch.Keys[2].Id);
            Assert.All(set.Channels, c => Assert.Contains(c.Keys, k => k.Tick == 60));
            Assert.All(set.Channels, c => Assert.DoesNotContain(c.Keys, k => k.Tick == 30));

            // 追加 = 全カーブへ評価値で打つ(X は 45 に既にある → そのまま)
            uint id45 = ch.AddKey(45);
            Assert.Equal(ch.Keys[1].Id, id45);
            Assert.All(set.Channels, c => Assert.Contains(c.Keys, k => k.Tick == 45));
            Assert.Equal(5, set[0].Keys.First(k => k.Tick == 45).Value);

            // 削除 = 全カーブから消える
            Assert.True(ch.RemoveKey(id45));
            Assert.All(set.Channels, c => Assert.DoesNotContain(c.Keys, k => k.Tick == 45));
            Assert.Equal(new long[] { 0, 60 }, ch.Keys.Select(k => k.Tick));
        }

        [Fact]
        public void CurveKeys_MoveOntoExistingTick_Replaces()
        {
            var set = new CurveSet(CurveSetKind.Float, TimeRate.Fps30);
            set.AddKeys(0, new float[] { 1 });
            set.AddKeys(10, new float[] { 2 });
            var ch = new CurveKeyChannel(set);
            uint id0 = ch.Keys[0].Id;
            ch.MoveKey(id0, 10);
            Assert.Single(ch.Keys);
            Assert.Equal(id0, ch.Keys[0].Id);
            Assert.Equal(1, set[0].Keys[0].Value); // 動かしたキーが残る
        }
    }
}
