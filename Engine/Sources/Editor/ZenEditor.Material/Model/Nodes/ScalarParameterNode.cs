using System;
using System.ComponentModel;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>
    /// 名前付きスカラパラメータ。出力のみ。<see cref="ConstantNode"/> と違い、値はシェーダに焼かず
    /// <c>GeneratedMaterialParams</c> のフィールド(=データ側)として出力される。値を変えても生成ソースは
    /// 不変なので再コンパイル不要(permutation が増えない)。
    /// </summary>
    [ZnClass]
    public sealed class ScalarParameterNode : MaterialNode, IParameterNode
    {
        public ScalarParameterNode() => AddOutput("Out", MaterialValueType.Float1);

        public override string Title => "Scalar Parameter";

        /// <summary>
        /// パラメータの永続的な同一性。既定は未採番(<see cref="Guid.Empty"/>)で、
        /// <see cref="MaterialParameterIds.Normalize"/> がグラフ境界で採番する。
        /// 詳細パネルには出さない(= エディタのノード複製時にプロパティ複写の対象からも外れる)。
        /// </summary>
        [Browsable(false)]
        [ZnProperty]
        public Guid ParameterId { get; set; }

        string IParameterNode.ParameterKind => "scalar";

        /// <summary>表示名。生成シェーダには現れないので、リネームしても再コンパイルは起きない。</summary>
        [DisplayName("Name")]
        [Category("Parameter")]
        [ZnProperty]
        public string ParameterName { get; set; } = "Param";

        /// <summary>既定値(データ側=パラメータバッファへ書く初期値。ソースには出ない)。</summary>
        [DisplayName("Default Value")]
        [Category("Parameter")]
        [ZnProperty]
        public float Value { get; set; }

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new ParamExpr(ParameterId, ParameterName, MaterialValueType.Float1, Value) { Source = this };
    }
}
