namespace ZenEditor.Material.Model
{
    /// <summary>
    /// マテリアルのシェーディングモデル(ライティングの解釈)。ブレンドモードとは独立な軸で、
    /// Opaque/Masked(G-Buffer に描かれるモード)でだけ意味を持つ。wire には載せない — 生成 PS が
    /// G-Buffer0 の alpha へ符号化し(Shaders: ZnShaders/Shading/Subsurface.slang)、ランタイム C++ は
    /// 画素単位でしか区別しない(product に列挙値のフィールドは無い)。
    /// </summary>
    public enum MaterialShadingModel
    {
        /// <summary>既定の deferred ライティング(GGX + Lambert)。</summary>
        Default = 0,

        /// <summary>
        /// サブサーフェス(肌)。拡散をスクリーンスペースで Burley プロファイルぼかし(r.SSS)+ 厚みに応じた
        /// 背面光の透過(厚みはシャドウマップ深度差 + Subsurface Thickness ピンの追加厚み)+ 二層鏡面。
        /// 生成ソースに evalSubsurfaceThickness のオーバーライドが入る(Default のソースは従来とバイト同一)。
        /// </summary>
        Subsurface = 1,

        /// <summary>
        /// 植生(葉・草)。G-Buffer0 alpha の [0.5, 0.75] 帯へ「Foliage Translucency」(葉の透過量)を符号化し、
        /// ライティングが各光源で背面光の透過項を足す(Foliage.md M1)。Opaque/Masked でだけ有効。
        /// 生成ソースに evalFoliageTranslucency のオーバーライドが入る(Default のソースは従来とバイト同一)。
        /// 両面描画は別プロパティ(TwoSided。product フラグ = ソース不変)。
        /// </summary>
        Foliage = 2,

        /// <summary>
        /// クリアコート(車の塗装・ニス・カーボン)。下地の GGX + 拡散の上に F0 = 0.04 の透明な誘電体層の
        /// 2 つ目の GGX ローブを重ね、下地を (1 - Fc) で減衰する(Docs/Design/ClearCoat.md)。
        /// 印は G-Buffer0 alpha(192/255)、量/粗さは G-Buffer2 の b/a(Shaders: ZnShaders/Shading/ClearCoat.slang)。
        /// 生成ソースに evalClearCoat のオーバーライドが入る(Default のソースは従来とバイト同一)。Opaque/Masked でだけ有効。
        /// </summary>
        ClearCoat = 3,

        /// <summary>
        /// Unlit(ライティング無し)。Emissive ピンの色をそのまま出す(Base Color/Roughness/Metallic/Normal/AO は使わない)。
        /// 印は G-Buffer0 alpha(224/255)、色は G-Buffer3 rgb(Docs/Design/GBufferEmissiveAoUnlit.md)。
        /// 生成ソースに isUnlit のオーバーライドが入る(Default のソースは従来とバイト同一)。Opaque/Masked でだけ有効
        /// (半透明は forward が既に Base Color + Emissive の unlit 経路)。
        /// </summary>
        Unlit = 4,

        /// <summary>
        /// サブサーフェス(プロファイル資産つき。Docs/Design/SubsurfaceScattering.md §8.1.1)。G-Buffer の印と厚みは
        /// Subsurface と共有し(ランタイムは区別しない)、追加で Subsurface Scale ピン(肌らしさの強さ。0 = 既定モデルと一致)と
        /// プロファイルの指定を持つ。生成ソースには evalSubsurfaceThickness に加えて、Scale が接続か既定値以外のときだけ
        /// evalSubsurfaceScale のオーバーライドが入る(Default / Subsurface のソースは従来とバイト同一)。Opaque/Masked でだけ有効。
        /// </summary>
        SubsurfaceProfile = 5,
    }
}
