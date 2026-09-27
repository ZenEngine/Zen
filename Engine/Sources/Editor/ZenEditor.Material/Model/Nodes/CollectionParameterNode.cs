using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>
    /// Material Parameter Collection の値(Docs/Design/MaterialParameterCollection.md)。参照(<see cref="Collection"/>)と
    /// パラメータ名(<see cref="ParameterName"/>)は <c>GeneratedMaterialParams</c> の <c>uint</c> 欄(コレクションバッファの
    /// bindless SRV + レジスタ index のパック)へ落ち、値はシェーダに焼かない(ランタイムが解決し、C# が書き換える)。
    /// 出力は float4(レジスタ 1 本)を共有し、スカラパラメータは <c>R</c>(x 成分)で取り出す(UE と同じく 1 ノード = 1 パラメータ)。
    /// </summary>
    [ZnClass]
    public sealed partial class CollectionParameterNode : MaterialNode
    {
        private readonly NodePin _rgba;
        private readonly NodePin _rgb;
        private readonly NodePin _r;
        private readonly NodePin _g;
        private readonly NodePin _b;
        private readonly NodePin _a;

        public CollectionParameterNode()
        {
            _rgba = AddOutput("RGBA", MaterialValueType.Float4);
            _rgb = AddOutput("RGB", MaterialValueType.Float3);
            _r = AddOutput("R", MaterialValueType.Float1);
            _g = AddOutput("G", MaterialValueType.Float1);
            _b = AddOutput("B", MaterialValueType.Float1);
            _a = AddOutput("A", MaterialValueType.Float1);
        }

        public override string Title => "Collection Parameter";

        /// <summary>参照するコレクション資産(cook では Hard import = 閉包に入る)。</summary>
        [ObservableProperty]
        [DisplayName("Collection")]
        [Category("Collection")]
        [ZnProperty]
        public partial HardAssetId<MaterialParameterCollectionAsset> Collection { get; set; }

        /// <summary>コレクション内のパラメータ名(スカラ/ベクトルとも)。生成シェーダには現れない。</summary>
        [DisplayName("Parameter Name")]
        [Category("Collection")]
        [ZnProperty]
        public string ParameterName { get; set; } = string.Empty;

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new CollectionParamExpr(Collection.Value, ParameterName) { Source = this };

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
