using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Curve;
using ZenEditor.CurveEditor.Document;

namespace ZenEditor.Tests
{
    /// <summary>
    /// CurveAssetDocument(UI 非依存): 資産 → チャンネルごとの FloatCurve、Capture で書き戻し、ジェスチャ/外挿変更が
    /// 1 件ずつの編集(前後スナップショット)になり Restore で戻ること。
    /// </summary>
    public class CurveAssetDocumentTests
    {
        [Fact]
        public void Load_BuildsOneTrackPerChannel()
        {
            var doc = new CurveAssetDocument(CurveLinearColorAsset.CreateDefault());
            Assert.Equal(4, doc.ChannelCount);
            Assert.Equal(new[] { "R", "G", "B", "A" }, doc.Curves.Tracks.Select(t => t.Name));
            Assert.All(doc.Channels, c => Assert.Equal(2, c.Keys.Count));
            Assert.Equal(0.5f, doc.Evaluate(0, 0.5), 5);
            Assert.Equal(1f, doc.Evaluate(3, 0.5), 5);
        }

        [Fact]
        public void Load_PadsMissingChannels()
        {
            var asset = new CurveVectorAsset(); // Channels 空(古い/壊れた資産)
            var doc = new CurveAssetDocument(asset);
            Assert.Equal(3, doc.ChannelCount);
            Assert.Equal(3, asset.Channels.Count);
        }

        [Fact]
        public void Gesture_CommitsOneEdit_AndRestoreUndoes()
        {
            var doc = new CurveAssetDocument(CurveFloatAsset.CreateDefault());
            var edits = new List<CurveAssetEdit>();
            doc.EditCommitted += edits.Add;

            using (doc.Curves.BeginEditScope())
            {
                doc.Channels[0].AddKey(500, 3f);
            }
            CurveAssetEdit edit = Assert.Single(edits);
            doc.Capture();
            Assert.Equal(3, doc.Asset.Channels[0].Keys.Count);
            Assert.Equal(3f, doc.Asset.Channels[0].Keys[1].Value);

            doc.Restore(edit.Before);
            Assert.Equal(2, doc.Channels[0].Keys.Count);
            Assert.Equal(2, doc.Asset.Channels[0].Keys.Count);
            doc.Restore(edit.After);
            Assert.Equal(3, doc.Channels[0].Keys.Count);
        }

        [Fact]
        public void EmptyGesture_DoesNotCommit()
        {
            var doc = new CurveAssetDocument(CurveFloatAsset.CreateDefault());
            int count = 0;
            doc.EditCommitted += _ => count++;
            using (doc.Curves.BeginEditScope()) { }
            Assert.Equal(0, count);
        }

        [Fact]
        public void SetExtrapolation_IsUndoable_AndCaptured()
        {
            var doc = new CurveAssetDocument(CurveVectorAsset.CreateDefault());
            var edits = new List<CurveAssetEdit>();
            doc.EditCommitted += edits.Add;
            doc.SetExtrapolation(1, CurveExtrapolation.Cycle, CurveExtrapolation.Oscillate);
            CurveAssetEdit edit = Assert.Single(edits);
            Assert.Equal(CurveAssetExtrapolation.Cycle, doc.Asset.Channels[1].PreExtrapolation);
            Assert.Equal(CurveAssetExtrapolation.Oscillate, doc.Asset.Channels[1].PostExtrapolation);
            Assert.Equal(CurveAssetExtrapolation.Constant, doc.Asset.Channels[0].PreExtrapolation);

            doc.Restore(edit.Before);
            Assert.Equal(CurveExtrapolation.Constant, doc.PreExtrapolationOf(1));

            // 同じ値への変更は積まない。
            doc.SetExtrapolation(0, CurveExtrapolation.Constant, null);
            Assert.Single(edits);
        }

        [Fact]
        public void SetChannelVisible_IsNotAnEdit_AndDropsSelection()
        {
            var doc = new CurveAssetDocument(CurveVectorAsset.CreateDefault());
            int count = 0;
            doc.EditCommitted += _ => count++;
            doc.Curves.SelectAll();
            Assert.Contains(doc.Curves.Selection, r => r.Curve == 2);
            doc.SetChannelVisible(2, false);
            Assert.False(doc.IsChannelVisible(2));
            Assert.DoesNotContain(doc.Curves.Selection, r => r.Curve == 2);
            Assert.Equal(0, count);
        }
    }
}
