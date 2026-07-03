namespace ZenEditor.Material.Cook
{
    /// <summary>
    /// cook 済みマテリアルの固定 PBR データ。<b>tagged binary(ZTBS)</b>で保存し、ランタイム C++ が
    /// 名前で読む(生バイト固定形式ではなく、C#/C++ で同じ直列化形式を使う=根本の相互運用)。
    /// フィールド名がランタイムとの契約(<c>MaterialAsset::Load</c> が同名で引く)。
    /// </summary>
    public sealed class CookedMaterial
    {
        public float BaseColorR { get; set; }
        public float BaseColorG { get; set; }
        public float BaseColorB { get; set; }
        public float BaseColorA { get; set; } = 1f;
        public float Roughness { get; set; } = 0.5f;
        public float Metallic { get; set; }

        /// <summary>参照テクスチャ Guid(0=無し)。ランタイムが bindless SRV index へ解決(後段)。</summary>
        public ulong AlbedoTexLow { get; set; }
        public ulong AlbedoTexHigh { get; set; }
    }
}
