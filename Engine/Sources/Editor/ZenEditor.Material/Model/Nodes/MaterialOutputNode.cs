using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>Final material surface output node.</summary>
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
        }

        public override string Title => "Material Output";

        public NodePin BaseColor { get; }
        public NodePin Roughness { get; }
        public NodePin Metallic { get; }
        public NodePin Emissive { get; }
        public NodePin Alpha { get; }

        public override MaterialExpr Lower(IMaterialLowering lowering) => lowering.LowerInput(BaseColor);
    }
}
