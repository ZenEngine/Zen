using ZenEditor.Core.Serialization;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;

namespace ZenEditor.Material
{
    /// <summary>Material graph asset plus its latest compiler artifact.</summary>
    // wire 型 ID を明示して C++ ランタイム(MaterialAsset::kTypeId)と一致させる。'MATL'。
    [AssetType("Zen.Material")]
    public sealed partial class MaterialAsset : Asset
    {
        // 通知プロパティにすること(TextureAsset と同じ規約)。編集(CaptureCompileResult)は毎回
        // 新インスタンスを再代入するので、PropertyChanged → AssetManager の自動 dirty 購読 →
        // 未保存マーク、が成立する(プレーン auto-property だと dirty にならない)。
        [ObservableProperty]
        [ZnProperty]
        public partial MaterialGraphDocument Graph { get; set; } = new();

        [ObservableProperty]
        [ZnProperty]
        public partial MaterialCompileArtifact Compiled { get; set; } = new();

        public MaterialGraph ToGraph() => Graph.ToGraph();

        public void CaptureCompileResult(MaterialGraph graph, SlangCompileResult result, bool hasErrors)
        {
            Graph = MaterialGraphDocument.FromGraph(graph);
            Compiled = MaterialCompileArtifact.FromResult(result, hasErrors);
        }
    }
}
