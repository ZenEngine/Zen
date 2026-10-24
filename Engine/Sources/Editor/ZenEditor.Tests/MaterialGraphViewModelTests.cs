using System.Linq;
using Avalonia;
using Xunit;
using ZenEditor.Material;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ノードグラフの編集操作(生成/接続/削除)を VM レベルで検証する。
    /// 実機 UI(Nodify)を介さずに「ノードを置いて繋ぐ」中身が動くことを保証する。
    /// </summary>
    public class MaterialGraphViewModelTests
    {
        // AssetEditor は required(注入漏れをコンパイル時に検出する設計)。テストは
        // 「サービス無し」を明示したピッカーを渡す(候補ゼロの素の表示になる)。
        private static MaterialGraphViewModel NewVm() =>
            new MaterialGraphViewModel(new MaterialGraph(), validator: null)
            {
                Editors = new ZenEditor.DetailPanel.PropertyEditorRegistry(),
            };

        private static NodeCatalogEntry Entry(string name) =>
            NodeCatalog.Entries.First(e => e.DisplayName == name);

        [Fact]
        public void Spawn_AddsNodeToGraph_AndSelectsIt()
        {
            MaterialGraphViewModel vm = NewVm();
            int before = vm.Nodes.Count; // 既定の Material Output が 1 つ

            vm.SpawnNodeCommand.Execute(Entry("Constant"));

            Assert.Equal(before + 1, vm.Nodes.Count);
            MaterialNodeViewModel added = vm.Nodes.Last();
            Assert.IsType<ConstantNode>(added.Model);
            Assert.Single(vm.SelectedNodes);
            Assert.Same(added, vm.SelectedNodes[0]); // 置いたら即選択(DetailPanel 表示)
        }

        [Fact]
        public void Connect_OutputToInput_CreatesConnection_AndMarksConnected()
        {
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            MaterialNodeViewModel constant = vm.Nodes.Last();
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);

            ConnectorViewModel outPin = constant.Output[0];
            ConnectorViewModel inPin = output.Input[0];

            // Nodify のドラッグと同じ経路: Start(始点) → Create(終点)。
            vm.StartConnectionCommand.Execute(outPin);
            vm.CreateConnectionCommand.Execute(inPin);

            Assert.Single(vm.Connections);
            Assert.Same(outPin, vm.Connections[0].Output);
            Assert.Same(inPin, vm.Connections[0].Input);
            Assert.True(outPin.IsConnected);
            Assert.True(inPin.IsConnected);
        }

        [Fact]
        public void Connect_DraggedFromInputToOutput_NormalizesDirection()
        {
            // 逆向き(入力→出力)にドラッグしても、出力→入力へ正規化されて繋がる。
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            MaterialNodeViewModel constant = vm.Nodes.Last();
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);

            vm.StartConnectionCommand.Execute(output.Input[0]);   // 始点が入力
            vm.CreateConnectionCommand.Execute(constant.Output[0]); // 終点が出力

            Assert.Single(vm.Connections);
            Assert.Same(constant.Output[0], vm.Connections[0].Output);
            Assert.Same(output.Input[0], vm.Connections[0].Input);
        }

        [Fact]
        public void CustomNode_SpecRename_KeepsConnection_AndRefreshesTitle()
        {
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            vm.SpawnNodeCommand.Execute(Entry("Custom"));
            MaterialNodeViewModel constant = vm.Nodes[^2];
            MaterialNodeViewModel custom = vm.Nodes[^1];

            vm.StartConnectionCommand.Execute(constant.Output[0]);
            vm.CreateConnectionCommand.Execute(custom.Input[0]);
            Assert.Single(vm.Connections);

            // リネーム(同数)= ピン in-place 更新 → 接続もコネクタ VM もそのまま、表示名だけ追従。
            ((ZenEditor.Material.Model.Nodes.CustomNode)custom.Model).InputsSpec = "Strength:float";

            Assert.Single(vm.Connections);
            Assert.Same(custom.Input[0], vm.Connections[0].Input);
            Assert.Equal("Strength", custom.Input[0].Title);
        }

        [Fact]
        public void CustomNode_SpecShrink_RemovesOrphanConnection()
        {
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            vm.SpawnNodeCommand.Execute(Entry("Custom"));
            MaterialNodeViewModel constant = vm.Nodes[^2];
            MaterialNodeViewModel custom = vm.Nodes[^1];
            var model = (ZenEditor.Material.Model.Nodes.CustomNode)custom.Model;

            model.InputsSpec = "A, B"; // 2 ピンへ拡張(コネクタ VM 再構築)
            Assert.Equal(2, custom.Input.Count);

            // 2 本目のピンへ接続してからスペックを縮小 → 接続はモデル/VM 両方から消える。
            vm.StartConnectionCommand.Execute(constant.Output[0]);
            vm.CreateConnectionCommand.Execute(custom.Input[1]);
            Assert.Single(vm.Connections);

            model.InputsSpec = "A";

            Assert.Single(custom.Input);
            Assert.Empty(vm.Connections);
            Assert.False(constant.Output[0].IsConnected); // 接続フラグも戻る
        }

        [Fact]
        public void Connect_SameDirectionOrSelf_IsRejected()
        {
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Add"));
            MaterialNodeViewModel add = vm.Nodes.Last();

            // 出力どうし(同方向)は無効。
            vm.StartConnectionCommand.Execute(add.Output[0]);
            vm.CreateConnectionCommand.Execute(add.Output[0]);
            Assert.Empty(vm.Connections);
        }

        [Fact]
        public void Input_IsSingleConnection_ReplacesExisting()
        {
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            MaterialNodeViewModel c1 = vm.Nodes[1];
            MaterialNodeViewModel c2 = vm.Nodes[2];
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);

            vm.StartConnectionCommand.Execute(c1.Output[0]);
            vm.CreateConnectionCommand.Execute(output.Input[0]);
            vm.StartConnectionCommand.Execute(c2.Output[0]);
            vm.CreateConnectionCommand.Execute(output.Input[0]); // 同じ入力へ繋ぎ直し

            Assert.Single(vm.Connections); // 既存は置き換わる
            Assert.Same(c2.Output[0], vm.Connections[0].Output);
            Assert.False(c1.Output[0].IsConnected);
        }

        [Fact]
        public void Delete_RemovesNode_AndItsConnections()
        {
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            MaterialNodeViewModel constant = vm.Nodes.Last();
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);
            vm.StartConnectionCommand.Execute(constant.Output[0]);
            vm.CreateConnectionCommand.Execute(output.Input[0]);

            vm.SelectedNodes.Clear();
            vm.SelectedNodes.Add(constant);
            vm.DeleteSelectionCommand.Execute(null);

            Assert.DoesNotContain(constant, vm.Nodes);
            Assert.Empty(vm.Connections);
        }

        [Fact]
        public void RemoveConnection_DisconnectsWire_AndClearsConnectedFlags()
        {
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            MaterialNodeViewModel constant = vm.Nodes.Last();
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);
            vm.StartConnectionCommand.Execute(constant.Output[0]);
            vm.CreateConnectionCommand.Execute(output.Input[0]);
            ConnectionViewModel wire = vm.Connections.Single();

            vm.RemoveConnectionCommand.Execute(wire);

            Assert.Empty(vm.Connections);
            Assert.False(constant.Output[0].IsConnected);
            Assert.False(output.Input[0].IsConnected);
        }

        [Fact]
        public void UnconnectedScalarInput_ShowsDefaultEditor_AndEditTriggersRecompile()
        {
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Add"));
            MaterialNodeViewModel add = vm.Nodes.Last();
            ConnectorViewModel inputA = add.Input[0];

            // 未接続のスカラ入力は固定値 TextBox を出す。
            Assert.True(inputA.ShowDefaultEditor);

            // 固定値を編集すると再コンパイルされ、生成 Slang に反映される。
            inputA.DefaultValue = 0.7f;
            // Add を出力へ繋いでコンパイル対象にする。
            vm.StartConnectionCommand.Execute(add.Output[0]);
            vm.CreateConnectionCommand.Execute(vm.Nodes.First(n => n.Model is MaterialOutputNode).Input[0]);
            Assert.Contains("0.7", vm.CompiledSlang);

            // 入力を接続すると TextBox は消える。
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            MaterialNodeViewModel c = vm.Nodes.Last();
            vm.StartConnectionCommand.Execute(c.Output[0]);
            vm.CreateConnectionCommand.Execute(inputA);
            Assert.False(inputA.ShowDefaultEditor);
        }

        [Fact]
        public void Split_InsertsReroute_IntoConnection_AsPassThrough()
        {
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            MaterialNodeViewModel c = vm.Nodes.Last();
            ((ConstantNode)c.Model).Value = 0.5f;
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);
            vm.StartConnectionCommand.Execute(c.Output[0]);
            vm.CreateConnectionCommand.Execute(output.Input[0]);
            ConnectionViewModel wire = vm.Connections.Single();

            // ダブルクリック相当の分割。
            wire.Split.Execute(new Point(200, 100));

            // 1本→2本(Constant→Reroute→Output)、Reroute ノードが挿入される。
            Assert.Equal(2, vm.Connections.Count);
            Assert.Contains(vm.Nodes, n => n.Model is RerouteNode);
            // パススルーなので値はそのまま生成 Slang に出る。
            Assert.Contains("0.5", vm.CompiledSlang);
        }

        [Fact]
        public void AddComment_WithSelection_CreatesEncompassingComment()
        {
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            MaterialNodeViewModel c = vm.Nodes.Last();
            c.Location = new Point(200, 200);
            vm.SelectedNodes.Clear();
            vm.SelectedNodes.Add(c);

            vm.AddCommentCommand.Execute(null);

            var comment = vm.Nodes.OfType<CommentNodeViewModel>().Single();
            // 選択ノードを内包(左上に寄り、サイズあり)。
            Assert.True(comment.Location.X < c.Location.X && comment.Location.Y < c.Location.Y);
            // サイズはモデル(単一の真実)が保持。
            Assert.True(comment.Comment.Width > 0 && comment.Comment.Height > 0);
        }

        [Fact]
        public void Connect_Vector3OutputToScalarInput_IsAllowed()
        {
            // Float3 出力をスカラ(Float1)入力へ繋げる(スカラブリッジで許可、実型はコンパイラが解決)。
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Vector3"));
            vm.SpawnNodeCommand.Execute(Entry("Add"));
            MaterialNodeViewModel v = vm.Nodes.First(n => n.Model is Vector3Node);
            MaterialNodeViewModel add = vm.Nodes.First(n => n.Model is AddNode);

            vm.StartConnectionCommand.Execute(v.Output[0]);
            vm.CreateConnectionCommand.Execute(add.Input[0]);

            Assert.Single(vm.Connections);
        }

        [Fact]
        public void Duplicate_ClonesSelectedNode_WithConfigValues()
        {
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            MaterialNodeViewModel c = vm.Nodes.Last();
            ((ConstantNode)c.Model).Value = 0.42f;
            int before = vm.Nodes.Count;

            vm.SelectedNodes.Clear();
            vm.SelectedNodes.Add(c);
            vm.DuplicateCommand.Execute(null);

            Assert.Equal(before + 1, vm.Nodes.Count);
            MaterialNodeViewModel clone = vm.Nodes.Last();
            Assert.IsType<ConstantNode>(clone.Model);
            Assert.NotSame(c.Model, clone.Model);
            Assert.Equal(0.42f, ((ConstantNode)clone.Model).Value); // [Config] 値が複製される
        }

        [Fact]
        public void CopyPaste_RecreatesNodes_AndIntraConnections()
        {
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            vm.SpawnNodeCommand.Execute(Entry("Add"));
            MaterialNodeViewModel c = vm.Nodes.First(n => n.Model is ConstantNode);
            MaterialNodeViewModel add = vm.Nodes.First(n => n.Model is AddNode);
            vm.StartConnectionCommand.Execute(c.Output[0]);
            vm.CreateConnectionCommand.Execute(add.Input[0]);
            int connBefore = vm.Connections.Count;

            vm.SelectedNodes.Clear();
            vm.SelectedNodes.Add(c);
            vm.SelectedNodes.Add(add);
            vm.CopySelectionCommand.Execute(null);
            vm.PasteAt(new Point(300, 200)); // 表示中心相当の座標へ貼り付け

            Assert.Equal(2, vm.Nodes.Count(n => n.Model is ConstantNode));
            Assert.Equal(2, vm.Nodes.Count(n => n.Model is AddNode));
            Assert.Equal(connBefore + 1, vm.Connections.Count); // 集合内の接続も複製
        }

        [Fact]
        public void Delete_OutputNode_IsRejected()
        {
            MaterialGraphViewModel vm = NewVm();
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);

            vm.SelectedNodes.Clear();
            vm.SelectedNodes.Add(output);
            vm.DeleteSelectionCommand.Execute(null);

            Assert.Contains(output, vm.Nodes); // ルートは消えない
        }
    

        [Fact]
        public void NodeCategory_MapsEachNodeKindToDistinctHeaderColor()
        {
            // 種別ごとの振り分けと、種別が違えばヘッダ色も違うこと(見分けるための色分けが潰れない)。
            Assert.Equal(NodeCategory.Output, NodeCategoryColors.Of(new MaterialOutputNode()));
            Assert.Equal(NodeCategory.Constant, NodeCategoryColors.Of(new ConstantNode()));
            Assert.Equal(NodeCategory.Constant, NodeCategoryColors.Of(new Vector3Node()));
            Assert.Equal(NodeCategory.Parameter, NodeCategoryColors.Of(new ScalarParameterNode()));
            Assert.Equal(NodeCategory.Parameter, NodeCategoryColors.Of(new VectorParameterNode()));
            Assert.Equal(NodeCategory.Texture, NodeCategoryColors.Of(new TextureSampleNode())); // IParameterNode よりテクスチャ優先
            Assert.Equal(NodeCategory.Input, NodeCategoryColors.Of(new TextureCoordinateNode()));
            Assert.Equal(NodeCategory.Input, NodeCategoryColors.Of(new TimeNode()));
            Assert.Equal(NodeCategory.Math, NodeCategoryColors.Of(new AddNode()));
            Assert.Equal(NodeCategory.Math, NodeCategoryColors.Of(new IfNode()));
            Assert.Equal(NodeCategory.Utility, NodeCategoryColors.Of(new RerouteNode()));

            var brushes = System.Enum.GetValues<NodeCategory>().Select(NodeCategoryColors.HeaderBrush).ToList();
            Assert.Equal(brushes.Count, brushes.Distinct().Count());

            var vm = new MaterialNodeViewModel(new TimeNode());
            Assert.Same(NodeCategoryColors.HeaderBrush(NodeCategory.Input), vm.HeaderBrush);
        }

        [Fact]
        public void OutputNode_HidesUnusedUnconnectedPins_PerBlendMode()
        {
            MaterialGraphViewModel vm = NewVm();
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);
            var model = (MaterialOutputNode)output.Model;
            ConnectorViewModel Pin(NodePin p) => output.Input.First(c => c.Pin == p);

            // 既定 Opaque: Opacity Mask / 水専用ピンは隠れ、Base Color は出ている。
            Assert.True(Pin(model.BaseColor).IsShown);
            Assert.False(Pin(model.OpacityMask).IsShown);
            Assert.False(Pin(model.Absorption).IsShown);

            model.BlendMode = MaterialBlendMode.Masked;
            Assert.True(Pin(model.OpacityMask).IsShown);

            model.BlendMode = MaterialBlendMode.SingleLayerWater;
            Assert.True(Pin(model.Absorption).IsShown);
            Assert.False(Pin(model.Metallic).IsShown);
        }

        [Fact]
        public void OutputNode_KeepsConnectedUnusedPinVisible_Grayed()
        {
            // 使われないピンでも接続済みなら隠さない(配線の行き先を消さない)。グレーアウトは維持。
            MaterialGraphViewModel vm = NewVm();
            vm.SpawnNodeCommand.Execute(Entry("Constant"));
            MaterialNodeViewModel constant = vm.Nodes.Last();
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);
            var model = (MaterialOutputNode)output.Model;
            ConnectorViewModel metallic = output.Input.First(c => c.Pin == model.Metallic);

            vm.StartConnectionCommand.Execute(constant.Output[0]);
            vm.CreateConnectionCommand.Execute(metallic);
            model.ShadingModel = MaterialShadingModel.Unlit; // Unlit は Metallic を使わない(半透明は使う = LitTranslucency.md)

            Assert.False(metallic.IsUsable);
            Assert.True(metallic.IsShown);
        }

        [Fact]
        public void StaticSwitch_DoesNotHideUntakenInput()
        {
            // 非表示は出力ノードだけの opt-in。Static Switch の取られない側はグレーアウトで見えたまま。
            var node = new MaterialNodeViewModel(new StaticSwitchNode { Value = true });
            Assert.All(node.Input, c => Assert.True(c.IsShown));
        }

        [Fact]
        public void DropTexture_CreatesTextureSampleReferencingIt_AtLocation()
        {
            MaterialGraphViewModel vm = NewVm();
            var tex = ZenEditor.Primitives.AssetId.New();
            var texType = ZenEditor.Primitives.AssetTypeId.Of(typeof(ZenEditor.Core.Assets.Texture2DAsset));
            string payload = ZenEditor.Core.Services.AssetDragPayload.Encode(new[] { (tex, texType) });

            Assert.True(vm.CanDropAssets(payload));
            Assert.True(vm.DropAssets(payload, new Point(120, 40)));

            MaterialNodeViewModel added = Assert.Single(vm.SelectedNodes);
            var sample = Assert.IsType<TextureSampleNode>(added.Model);
            Assert.Equal(tex, sample.Texture.Value);
            Assert.Equal(120, sample.EditorX);
            Assert.Equal(40, sample.EditorY);
        }

        [Fact]
        public void DropNonTexture_IsRejected()
        {
            MaterialGraphViewModel vm = NewVm();
            int before = vm.Nodes.Count;
            var mat = ZenEditor.Primitives.AssetTypeId.Hash("Zen.Material");
            string payload = ZenEditor.Core.Services.AssetDragPayload.Encode(new[] { (ZenEditor.Primitives.AssetId.New(), mat) });

            Assert.False(vm.CanDropAssets(payload));
            Assert.False(vm.DropAssets(payload, new Point(0, 0)));
            Assert.Equal(before, vm.Nodes.Count);
        }

        // 詳細パネル(NativeTarget)と Undo はノードのモデルへ直接書く。保存対象の MaterialAsset.Graph は Compile でしか差し替わらないので、
        // モデルの変更で再コンパイルしないと、変えた設定が資産に入らず保存しても残らない(出力ノードの Two Sided が開き直すと戻っていた)。
        [Fact]
        public void EditingNodeSettings_IsCapturedIntoTheAsset_AndSurvivesSaveAndReload()
        {
            var graph = new MaterialGraph();
            var asset = new MaterialAsset();
            _ = new MaterialGraphViewModel(graph, validator: null, asset: asset)
            {
                Editors = new ZenEditor.DetailPanel.PropertyEditorRegistry(),
            };
            Assert.False(asset.Graph.ToGraph().Output.TwoSided);

            graph.Output.TwoSided = true; // 詳細パネル / Undo と同じ = モデルへ直接書く
            Assert.True(asset.Graph.ToGraph().Output.TwoSided);
            graph.Output.BlendMode = MaterialBlendMode.Masked;
            Assert.Equal(MaterialBlendMode.Masked, asset.Graph.ToGraph().Output.BlendMode);
            Assert.True(asset.Compiled is not null);

            // 保存 → 読み込み(資産の wire を往復)しても残る。
            var serializer = new ZenEditor.Core.Serialization.FieldTaggedSerializer();
            MaterialAsset reloaded = serializer.Deserialize<MaterialAsset>(serializer.Serialize(asset));
            Assert.True(reloaded.Graph.ToGraph().Output.TwoSided);
            Assert.Equal(MaterialBlendMode.Masked, reloaded.Graph.ToGraph().Output.BlendMode);

            graph.Output.TwoSided = false; // Undo で戻した場合も資産へ写る
            Assert.False(asset.Graph.ToGraph().Output.TwoSided);
        }
    }
}
