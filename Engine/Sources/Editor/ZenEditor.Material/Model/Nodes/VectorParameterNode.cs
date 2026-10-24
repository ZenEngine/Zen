using System;
using System.ComponentModel;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;
using ZenEditor.Mathematics;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>
    /// 名前付きベクタパラメータ(常に Float4・カラー意味論で <see cref="LinearColor"/> を持つ)。
    /// <see cref="ScalarParameterNode"/> のベクタ版で、値はシェーダに焼かず
    /// <c>GeneratedMaterialParams</c> の float4 フィールド(=データ側)として出力される。
    /// Float2/Float3 が欲しい場合は専用ノードを増やさず swizzle 出力(RGB/R/G/B/A)で取り出す。
    /// 出力は基底 Float4 を共有し、各成分はスウィズルで取り出す(<see cref="TextureSampleNode"/> と同形)。
    /// </summary>
    [ZnClass]
    public sealed class VectorParameterNode : MaterialNode, IParameterNode
    {
        private readonly NodePin _rgba;
        private readonly NodePin _rgb;
        private readonly NodePin _r;
        private readonly NodePin _g;
        private readonly NodePin _b;
        private readonly NodePin _a;

        public VectorParameterNode()
        {
            _rgba = AddOutput("RGBA", MaterialValueType.Float4);
            _rgb = AddOutput("RGB", MaterialValueType.Float3);
            _r = AddOutput("R", MaterialValueType.Float1);
            _g = AddOutput("G", MaterialValueType.Float1);
            _b = AddOutput("B", MaterialValueType.Float1);
            _a = AddOutput("A", MaterialValueType.Float1);
        }

        public override string Title => "Vector Parameter";

        /// <summary>
        /// パラメータの永続的な同一性。既定は未採番(<see cref="Guid.Empty"/>)で、
        /// <see cref="MaterialParameterIds.Normalize"/> がグラフ境界で採番する。
        /// </summary>
        [Browsable(false)]
        [ZnProperty]
        public Guid ParameterId { get; set; }

        string IParameterNode.ParameterKind => "vector";

        /// <summary>表示名。生成シェーダには現れないので、リネームしても再コンパイルは起きない。</summary>
        [DisplayName("Name")]
        [Category("Parameter")]
        [ZnProperty]
        public string ParameterName { get; set; } = "Vector";

        /// <summary>既定値(データ側=パラメータバッファへ書く初期値。ソースには出ない)。</summary>
        [DisplayName("Default Value")]
        [Category("Parameter")]
        [ZnProperty]
        public LinearColor Value { get; set; } = LinearColor.White;

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new ParamExpr(
                ParameterId, ParameterName, MaterialValueType.Float4,
                new Vector4(Value.R, Value.G, Value.B, Value.A)) { Source = this };

        // 基底(Float4 パラメータ)から各出力ピンをスウィズルで取り出す。RGBA はそのまま共有。
        public override MaterialExpr LowerOutput(NodePin outputPin, MaterialExpr baseExpr)
        {
            if (outputPin == _rgba) { return baseExpr; }
            if (outputPin == _rgb) { return new SwizzleExpr(baseExpr, "rgb", MaterialValueType.Float3) { Source = this }; }
            if (outputPin == _r) { return new SwizzleExpr(baseExpr, "r", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _g) { return new SwizzleExpr(baseExpr, "g", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _b) { return new SwizzleExpr(baseExpr, "b", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _a) { return new SwizzleExpr(baseExpr, "a", MaterialValueType.Float1) { Source = this }; }
            return baseExpr;
        }
    }
}
