using ZenEditor.MaterialEditor.Compiler;

namespace ZenEditor.MaterialEditor.Model.Nodes
{
    /// <summary>
    /// マテリアルの最終出力(ルート)。コンパイラはここの入力からグラフを遡って HLSL を生成する。
    /// 削除不可・1 グラフに 1 つ。
    /// </summary>
    public sealed class MaterialOutputNode : MaterialNode
    {
        public MaterialOutputNode() => BaseColor = AddInput("Base Color", MaterialValueType.Float3);

        public override string Title => "Material Output";

        /// <summary>最終出力に流し込む入力ピン。</summary>
        public NodePin BaseColor { get; }

        // ルートは出力ピンを持たない。コンパイラが BaseColor を直接 lower するのでここは通常呼ばれない。
        public override MaterialExpr Lower(IMaterialLowering lowering) => lowering.LowerInput(BaseColor);
    }
}
