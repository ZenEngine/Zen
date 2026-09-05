using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Tracks;
using ZenEditor.Sequence;
using ZenEditor.SequenceEditor.Document;

namespace ZenEditor.Tests
{
    /// <summary>
    /// SequenceDocument の IChannelValueSource 実装: 行 → チャンネル(再生ヘッド位置の評価値とキー状態)、
    /// 値の書き込み = その時刻のキーを打つ / 更新(1 回の編集 = 1 件の EditCommitted)、キーマークのトグル、Transform の 3 分割行。
    /// </summary>
    public class SequenceChannelValueTests
    {
        private static (SequenceDocument Doc, TrackRow Location, TrackRow Group) Make()
        {
            SequenceAsset asset = SequenceAssetTests.MakeSample(out _, out _);
            var doc = new SequenceDocument(asset);
            TrackRow group = doc.Tracks.AllRows().First(r => r.Tag is CurveGroupRowTag);
            TrackRow location = group.Children[0];
            return (doc, location, group);
        }

        [Fact]
        public void TransformRow_SplitsIntoLocationRotationScale_WithSummaryKeys()
        {
            (SequenceDocument doc, TrackRow location, TrackRow group) = Make();
            Assert.Equal(new[] { "Location", "Rotation", "Scale" }, group.Children.Select(r => r.Name));
            Assert.True(group.ShowsSummaryKeys);
            Assert.Equal(new long[] { 0, 30 }, doc.Tracks.SummaryTicks(group));
            Assert.Equal(new long[] { 0, 30 }, location.Keys!.Keys.Select(k => k.Tick));
            Assert.Equal(6, ((CurveRowTag)group.Children[2].Tag!).ChannelOffset);
            doc.Tracks.SelectRow(group);
            Assert.Equal(9, doc.Curves.Tracks.Count);
            doc.Tracks.SelectRow(location);
            Assert.Equal(3, doc.Curves.Tracks.Count);
        }

        [Fact]
        public void ChannelsOf_EvaluatesAtPlayhead_AndReportsKeyState()
        {
            (SequenceDocument doc, TrackRow location, TrackRow group) = Make();
            IReadOnlyList<ChannelValueInfo> at30 = doc.ChannelsOf(location, 30);
            Assert.Equal(3, at30.Count);
            Assert.Equal("X", at30[0].Name);
            Assert.Equal(2, at30[0].Value, 3);                // X は 30 でキー(値 2)
            Assert.Equal(ChannelKeyState.Keyed, at30[0].State);
            Assert.Equal(ChannelKeyState.None, at30[1].State); // Y はキー無し
            IReadOnlyList<ChannelValueInfo> at15 = doc.ChannelsOf(location, 15);
            Assert.Equal(ChannelKeyState.Animated, at15[0].State);
            Assert.Empty(doc.ChannelsOf(group, 0));
            Assert.Empty(doc.ChannelsOf(doc.Tracks.Rows[0], 0)); // Camera Cuts
        }

        [Fact]
        public void SetChannelValue_WritesKeyAtPlayhead_OneEditPerGesture()
        {
            (SequenceDocument doc, TrackRow location, _) = Make();
            var edits = new List<SequenceEdit>();
            doc.EditCommitted += edits.Add;
            var x = ((CurveRowTag)location.Tag!).Curves[0];

            doc.BeginChannelEdit(location, 1);
            doc.SetChannelValue(location, 1, 45, 1);
            doc.SetChannelValue(location, 1, 45, 2.5);
            doc.EndChannelEdit(location, 1);
            var y = ((CurveRowTag)location.Tag!).Curves[1];
            Assert.Single(y.Keys);
            Assert.Equal((45L, 2.5f), (y.Keys[0].Tick, y.Keys[0].Value));
            Assert.Single(edits);

            // 既存キーの時刻なら値の更新(補間モードは保つ)
            doc.SetChannelValue(location, 0, 30, 9);
            Assert.Equal(2, x.Keys.Count);
            Assert.Equal(9, x.Keys[1].Value);
            Assert.Equal(ZenEditor.Controls.Curves.CurveInterpolation.Cubic, x.Keys[1].Interpolation); // サンプルの 30 は後勝ちで Cubic
            Assert.Equal(2, edits.Count);
            doc.Capture();
            Assert.Contains(doc.Asset.TransformTracks[0].Channels[1].Keys, k => k.Tick == 45 && k.Value == 2.5f);
        }

        private sealed class FakeContext : ISequenceValueContext
        {
            public SequenceBindingState ResolveBinding(SequenceBinding binding) => SequenceBindingState.Found;

            public bool TryReadCurrentTransform(SequenceBinding binding, out double[] values)
            {
                values = new double[] { 10, 20, 30, 0, 90, 0, 1, 1, 1 };
                return true;
            }

            public bool TryReadCurrent(SequenceBinding binding, SequencePropertyTrack track, out double[] values)
            {
                values = track.Kind switch
                {
                    SequenceValueKind.Bool => new double[] { 1 },
                    SequenceValueKind.Enum => new double[] { 2 },
                    _ => new double[] { 7.5 },
                };
                return true;
            }

            public IReadOnlyList<SequenceEnumEntry>? EnumEntries(SequencePropertyTrack track) =>
                track.Kind == SequenceValueKind.Enum ? new[] { new SequenceEnumEntry("Static", 0), new SequenceEnumEntry("Kinematic", 1), new SequenceEnumEntry("Dynamic", 2) } : null;
        }

        [Fact]
        public void NoKeys_ShowsEntityCurrentValue_AndFirstKeyUsesIt()
        {
            (SequenceDocument doc, TrackRow location, TrackRow group) = Make();
            doc.ValueContext = new FakeContext();
            // Location.Y にはキーが無い → レベル上の値 20 を見せる。X はキーあり → カーブの評価値。
            IReadOnlyList<ChannelValueInfo> loc = doc.ChannelsOf(location, 15);
            Assert.Equal(ChannelKeyState.None, loc[1].State);
            Assert.Equal(20, loc[1].Value);
            Assert.Equal(ChannelKeyState.Animated, loc[0].State);
            Assert.NotEqual(10, loc[0].Value);
            // Rotation.Y(オフセット 3 + 1)= 90
            Assert.Equal(90, doc.ChannelsOf(group.Children[1], 0)[1].Value);

            // 最初のキーは現在値で打たれる
            doc.ToggleChannelKey(location, 1, 15);
            var y = ((CurveRowTag)location.Tag!).Curves[1];
            Assert.Single(y.Keys);
            Assert.Equal(20f, y.Keys[0].Value);
            Assert.Equal(ChannelKeyState.Keyed, doc.ChannelsOf(location, 15)[1].State);
        }

        [Fact]
        public void BoolAndEnumTracks_UseToggleAndChoice()
        {
            SequenceAsset asset = SequenceAssetTests.MakeSample(out SequenceBinding hero, out _);
            var flag = new SequencePropertyTrack { Binding = hero.Id, ComponentType = "LightComponent", Field = "_castShadows", Kind = SequenceValueKind.Bool };
            flag.EnsureChannels();
            var motion = new SequencePropertyTrack { Binding = hero.Id, ComponentType = "RigidBodyComponent", Field = "_motion", Kind = SequenceValueKind.Enum };
            motion.EnsureChannels();
            asset.PropertyTracks.Add(flag);
            asset.PropertyTracks.Add(motion);
            var doc = new SequenceDocument(asset) { ValueContext = new FakeContext() };
            TrackRow flagRow = doc.Tracks.AllRows().First(r => r.Tag is CurveRowTag { Property: { } p } && p == flag);
            TrackRow motionRow = doc.Tracks.AllRows().First(r => r.Tag is CurveRowTag { Property: { } p } && p == motion);

            ChannelValueInfo f = doc.ChannelsOf(flagRow, 0)[0];
            Assert.Equal(ChannelValueKind.Toggle, f.Kind);
            Assert.Equal(1, f.Value);
            ChannelValueInfo m = doc.ChannelsOf(motionRow, 0)[0];
            Assert.Equal(ChannelValueKind.Choice, m.Kind);
            Assert.Equal(new[] { "Static", "Kinematic", "Dynamic" }, m.ChoiceNames);
            Assert.Equal(new double[] { 0, 1, 2 }, m.ChoiceValues);
            Assert.Equal(2, m.Value);

            // 書き込みはステップ補間のキー
            doc.SetChannelValue(motionRow, 0, 10, 1);
            var curve = ((CurveRowTag)motionRow.Tag!).Curves[0];
            Assert.Equal(ZenEditor.Controls.Curves.CurveInterpolation.Constant, curve.Keys[0].Interpolation);
            Assert.Equal(1f, curve.Keys[0].Value);
        }

        [Fact]
        public void ToggleChannelKey_AddsThenRemoves()
        {
            (SequenceDocument doc, TrackRow location, _) = Make();
            var x = ((CurveRowTag)location.Tag!).Curves[0];
            doc.ToggleChannelKey(location, 0, 15);
            Assert.Equal(3, x.Keys.Count);
            Assert.Equal(ChannelKeyState.Keyed, doc.ChannelsOf(location, 15)[0].State);
            Assert.Equal(x.Evaluate(15), x.Keys[1].Value, 3);
            doc.ToggleChannelKey(location, 0, 15);
            Assert.Equal(2, x.Keys.Count);
            location.IsLocked = true;
            doc.ToggleChannelKey(location, 0, 15);
            Assert.Equal(2, x.Keys.Count);
        }
    }
}
