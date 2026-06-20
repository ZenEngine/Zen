using ZenEditor.MaterialEditor.Compiler;
using ZenEditor.Reflection.Config;

namespace ZenEditor.MaterialEditor.Model.Nodes
{
    /// <summary>
    /// 名前付きスカラパラメータ。出力のみ。<see cref="ConstantNode"/> と違い、値はシェーダに焼かず
    /// <c>MaterialParams</c> のフィールド(=データ側)として出力される。値を変えても生成ソースは
    /// 不変なので再コンパイル不要(permutation が増えない)。
    /// </summary>
    public sealed class ScalarParameterNode : MaterialNode
    {
        public ScalarParameterNode() => AddOutput("Out", MaterialValueType.Float1);

        public override string Title => "Scalar Parameter";

        /// <summary>パラメータ名(コンパイラが有効な Slang 識別子へ正規化する)。</summary>
        [Config(DisplayName = "Name", Category = "Parameter")]
        public string ParameterName { get; set; } = "Param";

        /// <summary>既定値(データ側=パラメータバッファへ書く初期値。ソースには出ない)。</summary>
        [Config(DisplayName = "Default Value", Category = "Parameter")]
        public float Value { get; set; }

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new ParamExpr(ParameterName, MaterialValueType.Float1, Value) { Source = this };
    }
}
