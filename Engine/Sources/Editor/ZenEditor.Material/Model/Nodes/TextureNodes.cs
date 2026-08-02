using System;
using System.ComponentModel;
using ZenEditor.Core.Serialization;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>テクスチャ座標(UV0)。出力のみ(Float2)。<c>ctx.uv0</c> をそのまま出す。</summary>
    [ZnClass]
    public sealed class TextureCoordinateNode : MaterialNode
    {
        public TextureCoordinateNode() => AddOutput("UV", MaterialValueType.Float2);

        public override string Title => "Texture Coordinate";

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new TexCoordExpr { Source = this };
    }

    /// <summary>
    /// bindless テクスチャサンプル。参照(<see cref="Texture"/>)は <c>GeneratedMaterialParams</c> の
    /// <c>uint</c>(bindless SRV index)フィールドへ落ち、値はシェーダに焼かない(ランタイムが解決)。
    /// UV 未接続なら <see cref="TextureCoordinateNode"/> 相当(<c>ctx.uv0</c>)を既定に使う。
    /// 出力は基底 Float4 サンプルを共有し、RGB/R/G/B/A はスウィズルで取り出す。
    /// </summary>
    [ZnClass]
    public sealed partial class TextureSampleNode : MaterialNode, IParameterNode
    {
        private readonly NodePin _uv;
        private readonly NodePin _rgba;
        private readonly NodePin _rgb;
        private readonly NodePin _r;
        private readonly NodePin _g;
        private readonly NodePin _b;
        private readonly NodePin _a;

        public TextureSampleNode()
        {
            _uv = AddInput("UV", MaterialValueType.Float2);
            _rgba = AddOutput("RGBA", MaterialValueType.Float4);
            _rgb = AddOutput("RGB", MaterialValueType.Float3);
            _r = AddOutput("R", MaterialValueType.Float1);
            _g = AddOutput("G", MaterialValueType.Float1);
            _b = AddOutput("B", MaterialValueType.Float1);
            _a = AddOutput("A", MaterialValueType.Float1);
        }

        public override string Title => "Texture Sample";

        /// <summary>参照テクスチャ。データ側で bindless index へ解決される(変更で VM のサムネ更新を通知)。</summary>
        [ObservableProperty]
        [DisplayName("Texture")]
        [Category("Texture")]
        [ZnProperty]
        public partial AssetId<Texture2DAsset> Texture { get; set; }

        /// <summary>
        /// パラメータの永続的な同一性。既定は未採番(<see cref="Guid.Empty"/>)で、
        /// <see cref="MaterialParameterIds.Normalize"/> がグラフ境界で採番する。
        /// </summary>
        [Browsable(false)]
        [ZnProperty]
        public Guid ParameterId { get; set; }

        string IParameterNode.ParameterKind => "texture";

        /// <summary>表示名。生成シェーダには現れない。同一 Guid は 1 バインディングへ集約される。</summary>
        [DisplayName("Name")]
        [Category("Texture")]
        [ZnProperty]
        public string ParameterName { get; set; } = "Texture";

        public override MaterialExpr Lower(IMaterialLowering lowering)
        {
            MaterialExpr uv = lowering.LowerConnectedInput(_uv) ?? new TexCoordExpr { Source = this };
            return new TextureSampleExpr(ParameterId, ParameterName, Texture.Value, uv) { Source = this };
        }

        // 基底(Float4 サンプル)から各出力ピンをスウィズルで取り出す。RGBA はそのまま共有。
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
