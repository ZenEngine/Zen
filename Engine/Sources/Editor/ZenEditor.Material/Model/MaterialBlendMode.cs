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

        /// <summary>
        /// 半透明(straight alpha の見え方)。G-Buffer には描かれず、cook は forward PS だけを焼く
        /// (TranslucencyPass.md)。Alpha ピンが不透明度。現状 unlit(Base Color + Emissive のみ評価)。
        /// </summary>
        Translucent = 2,

        /// <summary>
        /// 加算合成。Translucent と同じ forward 経路・同じ PSO で、生成 PS が alpha を 0 で出すだけの差。
        /// Alpha ピンは加算強度(rgb に乗算)。現状 unlit。
        /// </summary>
        Additive = 3,

        /// <summary>
        /// 単層水(海洋専用。UE の Single Layer Water と同形)。ラスタ・屈折・ライティングの骨格は
        /// エンジンテンプレート(OceanWaterPixelStage)が持ち、グラフは水の物性だけを返す:
        /// Base Color = 散乱色(deep)/ Roughness / Normal(FFT 解析法線への摂動)/ Emissive +
        /// 水専用ピン(Absorption / Refraction / SSS / Foam)。OceanComponent の Material 参照からのみ
        /// 消費される(通常メッシュに貼ると診断マゼンタ)。cook は forward chunk だけを焼く。
        /// </summary>
        SingleLayerWater = 4,

        /// <summary>
        /// デカール(Docs/Design/Decal.md)。DecalComponent のマテリアルに使い、G-Buffer の色・法線・粗さ/金属を
        /// 箱の投影で書き換える。使うピンは Base Color / Roughness / Metallic / Normal / Alpha(不透明度)で、
        /// **つないだ出力だけを書く**(つないでいない出力は元のまま)。cook はデカールの PS だけを焼く(product 上は forward chunk)。
        /// </summary>
        Decal = 5,
    }
}
