using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Xunit;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// マテリアルグラフの全編集操作が Undo/Redo で往復すること(モデルと VM の両方が元に戻ること)を検証する。
    /// 加えて、ピンから空き地へのドラッグで出す「型で絞った追加パレット」と自動接続を検証する。
    /// </summary>
    public class MaterialGraphUndoTests
    {
        private readonly MaterialGraph _graph = new();
        private readonly UndoRedoHistory _undo = new();
        private readonly MaterialGraphViewModel _vm;

        public MaterialGraphUndoTests()
        {
            _vm = new MaterialGraphViewModel(_graph, validator: null, undo: _undo)
            {
                Editors = new ZenEditor.DetailPanel.PropertyEditorRegistry(),
            };
        }

        private MaterialNodeViewModel Output => _vm.Nodes.First(n => n.Model is MaterialOutputNode);

        private static NodeCatalogEntry Entry(string name) => NodeCatalog.Entries.First(e => e.DisplayName == name);

        private MaterialNodeViewModel Spawn(string name)
        {
            _vm.SpawnNodeCommand.Execute(Entry(name));
            return _vm.Nodes.Last();
        }

        private void Connect(ConnectorViewModel a, ConnectorViewModel b)
        {
            _vm.StartConnectionCommand.Execute(a);
            _vm.CreateConnectionCommand.Execute(b);
        }

        // モデルと VM が一致した「グラフの形」(ノード集合 + ピン組の接続集合)。
        private (HashSet<MaterialNode> Nodes, HashSet<(NodePin, NodePin)> Connections) Shape()
        {
            var nodes = _graph.Nodes.ToHashSet();
            var connections = _graph.Connections.Select(c => (c.From, c.To)).ToHashSet();
            Assert.Equal(nodes, _vm.Nodes.Select(n => n.Model).ToHashSet());
            Assert.Equal(connections, _vm.Connections.Select(c => (c.Output.Pin, c.Input.Pin)).ToHashSet());
            foreach (NodePin pin in _vm.Nodes.SelectMany(n => n.Input.Concat(n.Output)).Select(c => c.Pin))
            {
                ConnectorViewModel c = _vm.Nodes.Select(n => n.FindConnector(pin)).First(x => x != null)!;
                Assert.Equal(connections.Any(x => x.Item1 == pin || x.Item2 == pin), c.IsConnected);
            }
            return (nodes, connections);
        }

        private void AssertSameShape((HashSet<MaterialNode> Nodes, HashSet<(NodePin, NodePin)> Connections) expected)
        {
            var actual = Shape();
            Assert.True(expected.Nodes.SetEquals(actual.Nodes));
            Assert.True(expected.Connections.SetEquals(actual.Connections));
        }

        [Fact]
        public void AddNode_UndoRemoves_RedoRestores()
        {
            var before = Shape();
            MaterialNodeViewModel added = Spawn("Constant");
            var after = Shape();

            _undo.Undo();
            AssertSameShape(before);
            Assert.DoesNotContain(added, _vm.SelectedNodes); // 消えたノードが選択に残らない

            _undo.Redo();
            AssertSameShape(after);
            Assert.Contains(added, _vm.Nodes); // 同じ VM 個体が戻る(移動 Undo 等が参照を持つため)
        }

        [Fact]
        public void Connect_ReplacingExisting_UndoRestoresPreviousWire()
        {
            MaterialNodeViewModel a = Spawn("Constant");
            MaterialNodeViewModel b = Spawn("Vector3");
            ConnectorViewModel baseColor = Output.Input[0];
            Connect(a.Output[0], baseColor);
            var first = Shape();

            Connect(b.Output[0], baseColor); // 入力は単一接続 = a の配線が置き換わる
            var replaced = Shape();
            Assert.Single(replaced.Connections);

            _undo.Undo();
            AssertSameShape(first);
            _undo.Redo();
            AssertSameShape(replaced);
        }

        [Fact]
        public void Connect_SameWireAgain_DoesNotRecord()
        {
            MaterialNodeViewModel a = Spawn("Constant");
            Connect(a.Output[0], Output.Input[0]);
            int entries = _undo.AppliedCount;

            Connect(a.Output[0], Output.Input[0]);

            Assert.Equal(entries, _undo.AppliedCount);
        }

        [Fact]
        public void Disconnect_And_CutMany_AreOneUndoEach()
        {
            MaterialNodeViewModel a = Spawn("Constant");
            Connect(a.Output[0], Output.Input[1]); // Roughness
            Connect(a.Output[0], Output.Input[2]); // Metallic
            var connected = Shape();

            _vm.RemoveConnections(_vm.Connections.ToList());
            Assert.Empty(Shape().Connections);

            _undo.Undo(); // 切断線 1 回 = Undo 1 回で両方戻る
            AssertSameShape(connected);

            _vm.RemoveConnectionCommand.Execute(_vm.Connections[0]);
            Assert.Single(Shape().Connections);
            _undo.Undo();
            AssertSameShape(connected);
        }

        [Fact]
        public void InsertReroute_UndoRestoresDirectWire()
        {
            MaterialNodeViewModel a = Spawn("Constant");
            Connect(a.Output[0], Output.Input[1]);
            var direct = Shape();

            _vm.Connections[0].Split.Execute(new Point(100, 100));
            var rerouted = Shape();
            Assert.Equal(2, rerouted.Connections.Count);
            Assert.Contains(_vm.Nodes, n => n.Model is RerouteNode);

            _undo.Undo();
            AssertSameShape(direct);
            _undo.Redo();
            AssertSameShape(rerouted);
        }

        [Fact]
        public void DeleteNode_UndoRestoresNodeAndItsWires()
        {
            MaterialNodeViewModel a = Spawn("Constant");
            Connect(a.Output[0], Output.Input[1]);
            var before = Shape();

            _vm.SelectedNodes.Clear();
            _vm.SelectedNodes.Add(a);
            _vm.DeleteSelectionCommand.Execute(null);
            Assert.DoesNotContain(a.Model, Shape().Nodes);

            _undo.Undo();
            AssertSameShape(before);
            _undo.Redo();
            Assert.DoesNotContain(a.Model, Shape().Nodes);
        }

        [Fact]
        public void Duplicate_WithInternalWire_IsOneUndo()
        {
            MaterialNodeViewModel a = Spawn("Constant");
            MaterialNodeViewModel sat = Spawn("Saturate");
            Connect(a.Output[0], sat.Input[0]);
            var before = Shape();

            _vm.SelectedNodes.Clear();
            _vm.SelectedNodes.Add(a);
            _vm.SelectedNodes.Add(sat);
            _vm.DuplicateCommand.Execute(null);
            var duplicated = Shape();
            Assert.Equal(before.Nodes.Count + 2, duplicated.Nodes.Count);
            Assert.Equal(2, duplicated.Connections.Count);

            _undo.Undo();
            AssertSameShape(before);
        }

        [Fact]
        public void DefaultValueEdit_UndoRestoresValue()
        {
            ConnectorViewModel roughness = Output.Input[1];
            float original = roughness.DefaultValue;

            roughness.DefaultValue = 0.9f;
            _undo.Undo();
            Assert.Equal(original, roughness.Pin.DefaultValue);
            Assert.Equal(original, roughness.DefaultValue);
            _undo.Redo();
            Assert.Equal(0.9f, roughness.Pin.DefaultValue);
        }

        [Fact]
        public void CommentRenameAndResize_AreUndoable()
        {
            _vm.AddCommentCommand.Execute(null);
            var comment = Assert.IsType<CommentNodeViewModel>(_vm.Nodes.Last());
            string originalText = comment.Text;
            double originalWidth = comment.Comment.Width;

            comment.Text = "Renamed";
            _undo.Undo();
            Assert.Equal(originalText, comment.Comment.Text);
            Assert.Equal(originalText, comment.Text);

            _vm.BeginCommentResize(comment);
            comment.ResizeFrom("BR", 40, 20);
            _vm.EndCommentResize();
            Assert.Equal(originalWidth + 40, comment.Comment.Width);
            _undo.Undo();
            Assert.Equal(originalWidth, comment.Comment.Width);

            _undo.Undo(); // コメント追加そのもの
            Assert.DoesNotContain(comment, _vm.Nodes);
        }

        [Fact]
        public void DropTexture_IsUndoable()
        {
            var before = Shape();
            var texType = ZenEditor.Primitives.AssetTypeId.Of(typeof(ZenEditor.Core.Assets.Texture2DAsset));
            string payload = ZenEditor.Core.Services.AssetDragPayload.Encode(
                new[] { (ZenEditor.Primitives.AssetId.New(), texType), (ZenEditor.Primitives.AssetId.New(), texType) });

            Assert.True(_vm.DropAssets(payload, new Point(0, 0)));
            Assert.Equal(before.Nodes.Count + 2, Shape().Nodes.Count);

            _undo.Undo(); // 2 枚まとめて 1 回
            AssertSameShape(before);
        }

        // ===== ピンから空き地へのドラッグ =====

        [Fact]
        public void PinDroppedOnEmpty_RaisedWhenCompletedWithoutTarget()
        {
            MaterialNodeViewModel a = Spawn("Constant");
            ConnectorViewModel? dropped = null;
            _vm.PinDroppedOnEmpty += c => dropped = c;

            // Nodify は空き地で離すと (Source, null) で ConnectionCompletedCommand を呼ぶ。
            _vm.CompleteConnectionCommand.Execute(((object)a.Output[0], (object)null!));

            Assert.Same(a.Output[0], dropped);
            Assert.Empty(_vm.Connections);
        }

        [Fact]
        public void PaletteForPin_OnlyListsLinkableNodes()
        {
            // Texture Coordinate の出力(Float2)から: Float3 だけを受けるノードは出ず、UV を受ける Texture Sample は出る。
            MaterialNodeViewModel uv = Spawn("Texture Coordinate");
            var names = _vm.BuildPaletteItemsFor(uv.Output[0]).Select(i => i.DisplayName).ToList();

            Assert.Contains("Texture Sample", names);
            Assert.DoesNotContain("Texture Coordinate", names); // 入力ピンが無い
            Assert.DoesNotContain("Comment", names);
        }

        [Fact]
        public void SpawnLinkedNode_FromOutput_ConnectsExactTypePin_AsOneUndo()
        {
            MaterialNodeViewModel uv = Spawn("Texture Coordinate");
            var before = Shape();
            _vm.SetSpawnLocation(new Point(300, 50));

            _vm.SpawnLinkedNode(Entry("Texture Sample"), uv.Output[0]);

            MaterialNodeViewModel sample = _vm.Nodes.Last();
            Assert.IsType<TextureSampleNode>(sample.Model);
            ConnectionViewModel wire = Assert.Single(_vm.Connections);
            Assert.Same(uv.Output[0], wire.Output);
            Assert.Equal("UV", wire.Input.Pin.Name);
            Assert.Equal(300, sample.Model.EditorX);

            _undo.Undo(); // 追加と接続が 1 回で戻る
            AssertSameShape(before);
        }

        [Fact]
        public void SpawnLinkedNode_FromInput_PrefersSameTypeOutput_AndReplacesWire()
        {
            MaterialNodeViewModel c = Spawn("Constant");
            ConnectorViewModel baseColor = Output.Input[0]; // Float3
            Connect(c.Output[0], baseColor);
            var before = Shape();
            _vm.SetSpawnLocation(new Point(0, 0));

            _vm.SpawnLinkedNode(Entry("Texture Sample"), baseColor);

            ConnectionViewModel wire = _vm.Connections.Single(w => w.Input == baseColor);
            Assert.Equal("RGB", wire.Output.Pin.Name); // RGBA(Float4)より同型の RGB を優先
            Assert.True(_vm.Nodes.Last().Model.EditorX < 0); // 入力から引いたら左へ置く

            _undo.Undo();
            AssertSameShape(before); // 元の Constant → Base Color に戻る
        }
    }
}
