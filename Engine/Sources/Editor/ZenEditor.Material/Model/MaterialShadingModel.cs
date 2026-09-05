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
    }
}
