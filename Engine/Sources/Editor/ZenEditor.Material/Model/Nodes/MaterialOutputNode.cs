using ZenEditor.Material.Compiler;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>Final material surface output node.</summary>
    [ZnClass]
    public sealed class MaterialOutputNode : MaterialNode
    {
        public MaterialOutputNode()
        {
            // BaseColor の既定は中立グレー(0.8 = ランタイム GpuMaterial の既定と一致)。
            // 0 だと未接続(新規マテリアル含む)が (0,0,0,1)=真っ黒に cook され、貼った瞬間に黒く見える。
            BaseColor = AddInput("Base Color", MaterialValueType.Float3, 0.8f);
            Roughness = AddInput("Roughness", MaterialValueType.Float1, 0.5f);
            Metallic = AddInput("Metallic", MaterialValueType.Float1);
            Emissive = AddInput("Emissive", MaterialValueType.Float3);
            Alpha = AddInput("Alpha", MaterialValueType.Float1, 1.0f);
            // Normal は末尾に追加すること(保存済みグラフの接続はピン index 参照のため、途中挿入は互換を壊す)。
            // タンジェント空間・テクスチャ符号化([0,1])。未接続なら頂点法線のまま(摂動なし)。
            Normal = AddInput("Normal", MaterialValueType.Float3);
        }

        public override string Title => "Material Output";

        public NodePin BaseColor { get; }
        public NodePin Roughness { get; }
        public NodePin Metallic { get; }
        public NodePin Emissive { get; }
        public NodePin Alpha { get; }
        public NodePin Normal { get; }

        public override MaterialExpr Lower(IMaterialLowering lowering) => lowering.LowerInput(BaseColor);
    }
}
