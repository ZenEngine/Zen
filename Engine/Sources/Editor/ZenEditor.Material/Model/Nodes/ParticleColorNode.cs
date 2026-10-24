using ZenEditor.Material.Compiler;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>
    /// 粒の色ノード(出力のみ。Docs/Design/EffectSystem.md §3-2)。エフェクトの粒をこのマテリアルで描くとき、粒用の
    /// ピクセル段(EffectParticleMaterialPixelStage)が evalSurface の前に詰める粒の色(表示属性 Color)を読む。
    /// 色は露出で割り戻した値(粒の色 0.5 はシーンの明るさに依らず 0.5 に見える)。粒以外(メッシュ)で描くときは白(1,1,1,1)。
    /// 典型: Emissive = テクスチャ × Color、Opacity = テクスチャ.a × Alpha。
    /// </summary>
    [ZnClass]
    public sealed class ParticleColorNode : MaterialNode
    {
        private readonly NodePin _color;
        private readonly NodePin _alpha;
        private readonly NodePin _rgba;

        public ParticleColorNode()
        {
            // 出力順は保存済みグラフのピン index 互換のため末尾追加のみ。
            _color = AddOutput("Color", MaterialValueType.Float3);
            _alpha = AddOutput("Alpha", MaterialValueType.Float1);
            _rgba = AddOutput("RGBA", MaterialValueType.Float4);
        }

        public override string Title => "Particle Color";

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new ParticleColorExpr("color.rgb", MaterialValueType.Float3) { Source = this };

        public override MaterialExpr LowerOutput(NodePin outputPin, MaterialExpr baseExpr)
        {
            if (outputPin == _alpha) { return new ParticleColorExpr("color.a", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _rgba) { return new ParticleColorExpr("color", MaterialValueType.Float4) { Source = this }; }
            return baseExpr; // Color
        }
    }
}
