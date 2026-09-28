using System.Linq;
using Xunit;
using ZenEditor.Placement;
using ZenEditor.Placement.Model;
using ZenEditor.PlacementEditor.ViewModels;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests.Placement
{
    /// <summary>
    /// L5 エディタの view model(ProceduralLandscape.md §8): 新規グラフ(Output だけ)はコンパイルエラーを出して Output ノードを赤にする、
    /// バイオームエディタのレイヤー追加は資産へ反映され Undo で戻る。
    /// </summary>
    public class PlacementEditorViewModelTests
    {
        [Fact]
        public void NewGraph_WithUnconnectedOutput_ReportsCompileErrorOnTheOutputNode()
        {
            var graph = (PlacementGraphAsset)new PlacementGraphFactory().Create(null);
            var vm = new PlacementGraphViewModel(graph);
            Assert.True(vm.HasCompileError);
            Assert.Null(vm.LastProgram);
            Assert.False(string.IsNullOrEmpty(vm.StatusText));
            Assert.Contains(vm.Nodes, n => n.IsError);
        }

        [Fact]
        public void BiomeEditor_AddLayer_WritesTheAsset_AndUndoRemovesIt()
        {
            var biome = new VegetationSetAsset();
            var undo = new UndoRedoHistory();
            var vm = new VegetationSetEditorViewModel(biome, undo, null, null);
            Assert.Empty(vm.Layers);

            vm.AddLayerCommand.Execute(null);
            Assert.Single(vm.Layers);
            Assert.Single(biome.Layers);
            Assert.True(undo.CanUndo);

            undo.Undo();
            Assert.Empty(biome.Layers);
            Assert.DoesNotContain(vm.Layers, l => biome.Layers.Contains(l.Layer));
        }
    }
}
