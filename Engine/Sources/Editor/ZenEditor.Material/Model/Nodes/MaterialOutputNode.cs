using System.ComponentModel;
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
            // Normal 以降は末尾に追加すること(保存済みグラフの接続はピン index 参照のため、途中挿入は互換を壊す)。
            // タンジェント空間・テクスチャ符号化([0,1])。未接続なら頂点法線のまま(摂動なし)。
            Normal = AddInput("Normal", MaterialValueType.Float3);
            // Masked のときだけ評価される(Opaque では無視)。未接続の既定 1.0 = 何も抜けない。
            OpacityMask = AddInput("Opacity Mask", MaterialValueType.Float1, 1.0f);
            // WPO(オブジェクト空間の頂点位置オフセット)。**接続時のみ**頂点ステージ(evalVertex)が
            // 生成される(未接続の生成ソースは従来とバイト同一 = SourceHash/PSO 不変)。
            PositionOffset = AddInput("Position Offset", MaterialValueType.Float3);
        }

        public override string Title => "Material Output";

        public NodePin BaseColor { get; }
        public NodePin Roughness { get; }
        public NodePin Metallic { get; }
        public NodePin Emissive { get; }
        public NodePin Alpha { get; }
        public NodePin Normal { get; }
        public NodePin OpacityMask { get; }
        public NodePin PositionOffset { get; }

        private MaterialBlendMode _blendMode = MaterialBlendMode.Opaque;
        private float _opacityMaskClipValue = 0.3333f;

        /// <summary>
        /// ブレンドモード。既定 Opaque(wire 互換: 旧アセットはフィールド無し → 既定値)。
        /// Masked にすると生成 PS に「Opacity Mask &lt; クリップ値 → discard」が入る。
        /// </summary>
        [ZnProperty]
        [DisplayName("Blend Mode")]
        public MaterialBlendMode BlendMode
        {
            get => _blendMode;
            set => SetProperty(ref _blendMode, value);
        }

        /// <summary>
        /// マスクのクリップしきい値(Masked のときのみ有効)。値はソースへ焼かれず
        /// パラメータブロック("OpacityMaskClipValue"・well-known Guid)に載るため、
        /// 編集しても SourceHash は不変で、マテリアルインスタンスから override できる。
        /// </summary>
        [ZnProperty]
        [DisplayName("Opacity Mask Clip Value")]
        public float OpacityMaskClipValue
        {
            get => _opacityMaskClipValue;
            set => SetProperty(ref _opacityMaskClipValue, value);
        }

        /// <summary>
        /// Opacity Mask は Masked のときだけ消費される(他モードではグレーアウト)。
        /// Translucent/Additive は現状 unlit(forward PS が Base Color + Emissive + Alpha のみ評価)
        /// なので Roughness/Metallic/Normal をグレーアウトする(lit 化で解放)。
        /// </summary>
        public override bool IsInputUsable(NodePin pin)
        {
            if (pin == OpacityMask)
            {
                return BlendMode == MaterialBlendMode.Masked;
            }
            if (BlendMode is MaterialBlendMode.Translucent or MaterialBlendMode.Additive)
            {
                return pin != Roughness && pin != Metallic && pin != Normal;
            }
            return true;
        }

        public override MaterialExpr Lower(IMaterialLowering lowering) => lowering.LowerInput(BaseColor);
    }
}
