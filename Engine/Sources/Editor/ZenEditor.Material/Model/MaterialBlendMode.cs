namespace ZenEditor.Material.Model
{
    /// <summary>
    /// マテリアルのブレンドモード。C++ 側 wire(MaterialProduct.blendMode = u8)と値を一致させること。
    /// Masked は生成 PS に「Opacity Mask &lt; クリップ値 → discard」が焼き込まれる(アルファテスト)。
    /// </summary>
    public enum MaterialBlendMode
    {
        /// <summary>不透明(既定)。Opacity Mask ピンとクリップ値は無視される。</summary>
        Opaque = 0,

        /// <summary>マスク付き(アルファテスト)。Opacity Mask がクリップ値未満のピクセルを破棄する。</summary>
        Masked = 1,
    }
}
