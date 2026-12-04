using System.ComponentModel;
using ZenEditor.Material.Compiler;
using ZenEditor.Core.Assets;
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
            // ---- SingleLayerWater 専用ピン(末尾追加 = 保存済みグラフのピン index 互換)。 ----
            // 水以外のモードではグレーアウト(IsInputUsable)。lower も水モードのときだけ行う =
            // 既存モードの生成ソースはバイト同一(SourceHash/PSO 不変)。
            Absorption = AddInput("Absorption", MaterialValueType.Float3, 0.15f);      // Beer-Lambert 係数(1/m)
            RefractionStrength = AddInput("Refraction Strength", MaterialValueType.Float1, 1.0f);
            SssStrength = AddInput("SSS Strength", MaterialValueType.Float1, 1.0f);
            FoamColor = AddInput("Foam Color", MaterialValueType.Float3, 0.9f);
            FoamRoughness = AddInput("Foam Roughness", MaterialValueType.Float1, 0.6f);
            // 2026-09-03 追加(末尾)。Foam Mask = coverage 乗数(テクスチャで泡を削る/足す)、
            // Specular Scale = F0 乗数、Scatter Intensity = 散乱色乗数(深さ/時刻のグラデーションは
            // Water Info ノードと組み合わせてグラフで組む)。
            FoamMask = AddInput("Foam Mask", MaterialValueType.Float1, 1.0f);
            SpecularScale = AddInput("Specular Scale", MaterialValueType.Float1, 1.0f);
            ScatterIntensity = AddInput("Scatter Intensity", MaterialValueType.Float1, 1.0f);
            // ---- Shading Model = Subsurface 専用ピン(2026-09-04 追加・末尾)。**追加**厚み: 0 = シャドウマップ
            //      由来の幾何厚みだけで透過(既定)/ 1 = プロファイルの Thickness Scale ぶん厚く扱う(透過を抑える)。
            //      lower は Subsurface のときだけ = Default の生成ソースはバイト同一(SourceHash/PSO 不変)。 ----
            SubsurfaceThickness = AddInput("Subsurface Thickness", MaterialValueType.Float1, 0.0f);
            // ---- Shading Model = Foliage 専用ピン(2026-09-06 追加・末尾)。葉の透過量 0..1(背面光がどれだけ抜けるか)。
            //      lower は Foliage のときだけ = Default の生成ソースはバイト同一(SourceHash/PSO 不変)。 ----
            FoliageTranslucency = AddInput("Foliage Translucency", MaterialValueType.Float1, 0.5f);
            // ---- Shading Model = Clear Coat 専用ピン(2026-09-27 追加・末尾)。Clear Coat = コートの量 0..1(既定 1 = 全面)、
            //      Clear Coat Roughness = コートの粗さ 0..1(既定 0.1 = 磨いた塗装。下地の Roughness とは独立)。
            //      lower は Clear Coat のときだけ = Default の生成ソースはバイト同一(SourceHash/PSO 不変)。 ----
            ClearCoat = AddInput("Clear Coat", MaterialValueType.Float1, 1.0f);
            ClearCoatRoughness = AddInput("Clear Coat Roughness", MaterialValueType.Float1, 0.1f);
            // ---- マテリアル AO(2026-10-01 追加・末尾)。0..1、既定 1 = 遮蔽なし。G-Buffer3 a に書かれ、ライティングが
            //      SSAO と min で合成して環境光にだけ掛ける(GBufferEmissiveAoUnlit.md)。接続時か既定値以外のときだけ
            //      evalAmbientOcclusion が生成される(未使用の生成ソースは従来とバイト同一 = SourceHash/PSO 不変)。 ----
            AmbientOcclusion = AddInput("Ambient Occlusion", MaterialValueType.Float1, 1.0f);
            // ---- Shading Model = SubsurfaceProfile 専用ピン(2026-10-04 追加・末尾)。肌らしさの強さ 0..1(既定 1)。
            //      0 = その画素は既定のシェーディングモデルと同じ結果(ぼかし・二層鏡面・透過のすべてが 0 へ寄る。
            //      SubsurfaceScattering.md §8.4)。接続時か既定値以外のときだけ evalSubsurfaceScale が生成される
            //      (未使用の生成ソースは Subsurface と同じ = SourceHash/PSO 不変)。 ----
            SubsurfaceScale = AddInput("Subsurface Scale", MaterialValueType.Float1, 1.0f);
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
        public NodePin Absorption { get; }
        public NodePin RefractionStrength { get; }
        public NodePin SssStrength { get; }
        public NodePin FoamColor { get; }
        public NodePin FoamRoughness { get; }
        public NodePin FoamMask { get; }
        public NodePin SpecularScale { get; }
        public NodePin ScatterIntensity { get; }
        public NodePin SubsurfaceThickness { get; }
        public NodePin FoliageTranslucency { get; }
        public NodePin ClearCoat { get; }
        public NodePin ClearCoatRoughness { get; }
        public NodePin AmbientOcclusion { get; }
        public NodePin SubsurfaceScale { get; }

        private MaterialBlendMode _blendMode = MaterialBlendMode.Opaque;
        private MaterialShadingModel _shadingModel = MaterialShadingModel.Default;
        private float _opacityMaskClipValue = 0.3333f;
        private bool _twoSided;
        private bool _specularAntiAliasing;
        private bool _compositeAfterDepthOfField;
        private HardAssetId<SubsurfaceProfileAsset> _subsurfaceProfile;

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
        /// シェーディングモデル。既定 Default(wire 互換: 旧アセットはフィールド無し → 既定値)。
        /// Subsurface は Opaque/Masked でだけ有効(半透明/水は G-Buffer を経由しないため無視される)。
        /// </summary>
        [ZnProperty]
        [DisplayName("Shading Model")]
        public MaterialShadingModel ShadingModel
        {
            get => _shadingModel;
            set => SetProperty(ref _shadingModel, value);
        }

        /// <summary>
        /// 肌(サブサーフェス)のシェーディングが実際に効く組み合わせか(Subsurface または SubsurfaceProfile、かつ G-Buffer に描くモード)。
        /// 2 つのモデルは G-Buffer の印と厚みを共有するので、厚みピン・分離の要求(UsesSubsurface)はどちらでも有効。
        /// </summary>
        public bool IsSubsurfaceActive =>
            ShadingModel is MaterialShadingModel.Subsurface or MaterialShadingModel.SubsurfaceProfile
            && BlendMode is MaterialBlendMode.Opaque or MaterialBlendMode.Masked;

        /// <summary>SubsurfaceProfile 固有の欄(Subsurface Scale・プロファイルの指定)が効く組み合わせか。</summary>
        public bool IsSubsurfaceProfileActive =>
            ShadingModel == MaterialShadingModel.SubsurfaceProfile
            && BlendMode is MaterialBlendMode.Opaque or MaterialBlendMode.Masked;

        /// <summary>Foliage シェーディングが実際に効く組み合わせか(Foliage かつ G-Buffer に描くモード)。</summary>
        public bool IsFoliageActive =>
            ShadingModel == MaterialShadingModel.Foliage
            && BlendMode is MaterialBlendMode.Opaque or MaterialBlendMode.Masked;

        /// <summary>Clear Coat シェーディングが実際に効く組み合わせか(ClearCoat かつ G-Buffer に描くモード)。</summary>
        public bool IsClearCoatActive =>
            ShadingModel == MaterialShadingModel.ClearCoat
            && BlendMode is MaterialBlendMode.Opaque or MaterialBlendMode.Masked;

        /// <summary>Unlit が実際に効く組み合わせか(水以外。半透明も forward が emissive だけを出す = LitTranslucency.md §2.3)。</summary>
        public bool IsUnlitActive =>
            ShadingModel == MaterialShadingModel.Unlit
            && BlendMode != MaterialBlendMode.SingleLayerWater && BlendMode != MaterialBlendMode.Decal;

        /// <summary>Unlit を G-Buffer に描くか(Opaque / Masked。印 224 と G-Buffer3 の色)。</summary>
        public bool IsUnlitGBuffer =>
            IsUnlitActive && BlendMode is MaterialBlendMode.Opaque or MaterialBlendMode.Masked;

        /// <summary>マテリアル AO が消費される組み合わせか(水・Unlit 以外。半透明は環境光に掛ける)。</summary>
        public bool IsAmbientOcclusionUsable =>
            BlendMode != MaterialBlendMode.SingleLayerWater && BlendMode != MaterialBlendMode.Decal
            && ShadingModel != MaterialShadingModel.Unlit;

        /// <summary>
        /// 両面描画(Foliage.md M1)。cook は生成ソースを変えず product の flags(bit0)に載せる =
        /// SourceHash/PSO 共有は不変で、ランタイムが cull None の PSO バリアント/両面バケットを選ぶ。
        /// 裏面は法線が視線側へ反転される(葉・布・紙向け)。
        /// </summary>
        [ZnProperty]
        [DisplayName("Two Sided")]
        public bool TwoSided
        {
            get => _twoSided;
            set => SetProperty(ref _twoSided, value);
        }

        /// <summary>
        /// 幾何スペキュラ AA(RenderPipeline.md §2-1-b)。画素内で補間頂点法線が振れる量を粗さへ畳み、遠景・高密度メッシュの
        /// 鏡面のちらつきを抑える。既定 Off: 細い三角形・輪郭・法線の折れ目で粗さを過大に見積もり、滑らかな金属の縁が光るため
        /// (glTF NormalTangentTest の金の球)。ちらつきが目立つマテリアルだけ On にする。生成ソースに override が入る(Off は従来とバイト同一)。
        /// </summary>
        [ZnProperty]
        [DisplayName("Specular Anti-Aliasing")]
        public bool SpecularAntiAliasing
        {
            get => _specularAntiAliasing;
            set => SetProperty(ref _specularAntiAliasing, value);
        }

        /// <summary>幾何スペキュラ AA が実際に効く組み合わせか(G-Buffer と半透明 forward。水は常に有効・デカールと Unlit は対象外)。</summary>
        public bool IsSpecularAntiAliasingActive =>
            SpecularAntiAliasing && !IsUnlitActive
            && BlendMode is not (MaterialBlendMode.SingleLayerWater or MaterialBlendMode.Decal);

        /// <summary>
        /// 半透明を DOF / モーションブラーの**後**に合成する(分離半透明。TranslucencyPass.md §10)。cook は生成ソースを変えず
        /// product の flags(bit3)に載せる = SourceHash/PSO 共有は不変で、ランタイムが別の層へ描く PSO とリストを選ぶ。
        /// 背景の深度・速度でボケたり流れたりしなくなる(粒・火花・ガラス越しの表示向け)。代わりに TAA を受けない。
        /// Translucent / Additive 以外では無視される。
        /// </summary>
        [ZnProperty]
        [DisplayName("Composite After DOF")]
        public bool CompositeAfterDepthOfField
        {
            get => _compositeAfterDepthOfField;
            set => SetProperty(ref _compositeAfterDepthOfField, value);
        }

        /// <summary>DOF 後の合成が実際に効く組み合わせか(半透明 = Translucent / Additive だけ)。</summary>
        public bool IsCompositeAfterDepthOfFieldActive =>
            CompositeAfterDepthOfField && BlendMode is MaterialBlendMode.Translucent or MaterialBlendMode.Additive;

        /// <summary>
        /// サブサーフェスのプロファイル資産(Shading Model = SubsurfaceProfile のときだけ有効。SubsurfaceScattering.md §8.1)。
        /// 未指定 = 既定のプロファイル(枠 0 = r.SSS.*)。資産の同一性は生成ソースに現れない(パラメータブロックの枠番号の欄を
        /// ランタイムが書く)ので、プロファイルを差し替えても SourceHash/PSO は不変。cook では Hard import = 閉包に入る。
        /// </summary>
        [ZnProperty]
        [DisplayName("Subsurface Profile")]
        public HardAssetId<SubsurfaceProfileAsset> SubsurfaceProfile
        {
            get => _subsurfaceProfile;
            set => SetProperty(ref _subsurfaceProfile, value);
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
        /// Translucent/Additive は不透明と同じ式で照らす(LitTranslucency.md)ので Roughness/Metallic/Normal も有効。
        /// </summary>
        public override bool IsInputUsable(NodePin pin)
        {
            bool waterPin = pin == Absorption || pin == RefractionStrength || pin == SssStrength
                || pin == FoamColor || pin == FoamRoughness || pin == FoamMask || pin == SpecularScale
                || pin == ScatterIntensity;
            if (BlendMode == MaterialBlendMode.SingleLayerWater)
            {
                // 水: Base Color = 散乱色 / Roughness / Normal(FFT 法線への摂動)/ Emissive + 水専用ピン。
                // Metallic/Alpha/OpacityMask/WPO(頂点変位はエンジン FFT)は未使用。
                return waterPin || pin == BaseColor || pin == Roughness || pin == Normal || pin == Emissive;
            }
            if (waterPin)
            {
                return false; // 水専用ピンは他モードで未使用
            }
            if (BlendMode == MaterialBlendMode.Decal)
            {
                // デカール: 色・粗さ・金属・法線・不透明度(Alpha)だけ(Docs/Design/Decal.md)。
                return pin == BaseColor || pin == Roughness || pin == Metallic || pin == Normal || pin == Alpha;
            }
            if (pin == SubsurfaceThickness)
            {
                return IsSubsurfaceActive;
            }
            if (pin == SubsurfaceScale)
            {
                return IsSubsurfaceProfileActive;
            }
            if (pin == FoliageTranslucency)
            {
                return IsFoliageActive;
            }
            if (pin == ClearCoat || pin == ClearCoatRoughness)
            {
                return IsClearCoatActive;
            }
            if (pin == OpacityMask)
            {
                return BlendMode == MaterialBlendMode.Masked;
            }
            if (pin == AmbientOcclusion)
            {
                return IsAmbientOcclusionUsable;
            }
            if (IsUnlitActive)
            {
                // Unlit: 色は Emissive ピンだけ(Base Color 等のライティング入力は使わない)。WPO は有効。半透明は Alpha も使う。
                return pin == Emissive || pin == PositionOffset
                    || (pin == Alpha && BlendMode is MaterialBlendMode.Translucent or MaterialBlendMode.Additive);
            }
            // 半透明も不透明と同じ式で照らす(LitTranslucency.md)= Roughness / Metallic / Normal / AO も使う。
            return true;
        }

        /// <summary>
        /// Blend Mode / Shading Model で使われないピンは未接続なら隠す(水専用・SSS・Foliage ピン等で
        /// ノードが縦に伸びるのを防ぐ)。ピン自体はモデルに常に全部ある = 保存済みグラフの
        /// ピン index 互換とモード切替時の配線保持はそのまま。
        /// </summary>
        public override bool HidesUnusableInputs => true;

        public override MaterialExpr Lower(IMaterialLowering lowering) => lowering.LowerInput(BaseColor);
    }
}
