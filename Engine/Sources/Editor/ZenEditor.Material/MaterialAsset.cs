using ZenEditor.Core.Assets;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;

namespace ZenEditor.Material
{
    /// <summary>Material graph asset plus its latest compiler artifact.</summary>
    // wire 型 ID を明示して C++ ランタイム(MaterialAsset::kTypeId)と一致させる。'MATL'。
    [AssetType(0x4D41544Cu)]
    public sealed class MaterialAsset : Asset
    {
        public MaterialGraphDocument Graph { get; set; } = new();
        public MaterialCompileArtifact Compiled { get; set; } = new();

        public MaterialGraph ToGraph() => Graph.ToGraph();

        public void CaptureCompileResult(MaterialGraph graph, SlangCompileResult result, bool hasErrors)
        {
            Graph = MaterialGraphDocument.FromGraph(graph);
            Compiled = MaterialCompileArtifact.FromResult(result, hasErrors);
        }
    }
}
