using ZenEditor.Core.Assets;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;

namespace ZenEditor.Material
{
    /// <summary>Material graph asset plus its latest compiler artifact.</summary>
    public sealed class MaterialAsset : IAsset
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
