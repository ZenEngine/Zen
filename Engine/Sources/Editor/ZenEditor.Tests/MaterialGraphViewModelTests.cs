using System.Linq;
using Xunit;
using ZenEditor.MaterialEditor.Model;
using ZenEditor.MaterialEditor.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ノードグラフの編集操作(生成/接続/削除)を VM レベルで検証する。
    /// 実機 UI(Nodify)を介さずに「Unreal 風にノードを置いて繋ぐ」中身が動くことを保証する。
    /// </summary>
    public class MaterialGraphViewModelTests
    {
        private static MaterialGraphViewModel NewVm() =>
            new MaterialGraphViewModel(new MaterialGraph(), validator: null);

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
        public void Delete_OutputNode_IsRejected()
        {
            MaterialGraphViewModel vm = NewVm();
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);

            vm.SelectedNodes.Clear();
            vm.SelectedNodes.Add(output);
            vm.DeleteSelectionCommand.Execute(null);

            Assert.Contains(output, vm.Nodes); // ルートは消えない
        }
    }
}
