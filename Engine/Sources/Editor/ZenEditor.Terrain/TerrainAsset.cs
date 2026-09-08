using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>高さソースのコンテナ形式(デコードは cook 側 native = Zen-TerrainCooker)。</summary>
    public enum TerrainSourceFormat : byte
    {
        Exr = 0,   // OpenEXR(R = 高さ)。Houdini/Gaea の float 出力
        R16 = 1,   // ヘッダ無し LE u16 行優先(UE/Unity 互換の raw。SourceWidth/SourceHeight 必須)
        Png16 = 2, // PNG(16bit グレー推奨。8bit も可)
    }

    /// <summary>地表マテリアル層(≤16)。テクスチャ参照は ImportMap の Hard 参照として機械生成される。</summary>
    public sealed class TerrainLayer
    {
        [ZnProperty] public AssetId<Texture2DAsset> Albedo { get; set; }
        [ZnProperty] public AssetId<Texture2DAsset> Normal { get; set; }
        /// <summary>AO/Roughness/Metallic パック(A = 高さブレンド用の高さ)。</summary>
        [ZnProperty] public AssetId<Texture2DAsset> Arm { get; set; }
        [ZnProperty] public float TilingMeters { get; set; } = 4.0f;
        [ZnProperty] public float HeightBlendSharpness { get; set; } = 0.2f;
        /// <summary>被覆ルール(TerrainSurfaceComposite.md §2.3)。傾斜 [Start, End] 度の範囲でこの層を自動的に重ねる。</summary>
        [ZnProperty] public float CoverageSlopeStartDeg { get; set; } = 0.0f;
        [ZnProperty] public float CoverageSlopeEndDeg { get; set; } = 90.0f;
        /// <summary>高度 [Start, End] m の範囲(Start == End は高度条件なし)。</summary>
        [ZnProperty] public float CoverageHeightStart { get; set; } = 0.0f;
        [ZnProperty] public float CoverageHeightEnd { get; set; } = 0.0f;
        /// <summary>手塗り ID に対する強さ(0 = 無効。既定)。</summary>
        [ZnProperty] public float CoverageStrength { get; set; } = 0.0f;
    }

    /// <summary>
    /// 地形のオーサリングアセット。**Create → Terrain で空のまま作り、エディタ(または <c>zen terrain.import-heightmap</c>)で
    /// ハイトマップ/マテリアル ID マップを取り込む**(UE Landscape の Import Heightmap と同じ順序。ファイルドロップの
    /// importer は持たない=通常のテクスチャ設定と混ざらない)。ソースは高さ場の**元ファイルそのもの**(bulk[0])と
    /// 任意のマテリアル ID PNG(bulk[1])。セクタ分割(128m / 257²)・quadtree 間引き・R16 量子化は cook 側 native。
    /// 高さの実値 = HeightOffset + v * HeightScale(EXR は v=R そのまま、R16/PNG は v=u16/65535)。
    /// </summary>
    // wire ID は native の kTerrainAssetTypeId(ZnAsset/AssetTypeIds.h)と一致させる。"TRRN"。
    [AssetType(0x4E525254u)]
    public sealed partial class TerrainAsset : Asset
    {
        [Browsable(false)]
        [ZnProperty]
        public TerrainSourceFormat SourceFormat { get; set; } = TerrainSourceFormat.R16;

        /// <summary>ソース画像の寸法(取り込み時に確定。R16 は必須、EXR/PNG は 0 = cook がヘッダから決める)。</summary>
        [DisplayName("Source Width")]
        [ReadOnly(true)]
        [ZnProperty]
        public int SourceWidth { get; set; }

        [DisplayName("Source Height")]
        [ReadOnly(true)]
        [ZnProperty]
        public int SourceHeight { get; set; }

        /// <summary>LOD0 セクタ(128m)の個数。0 = 自動(cook がソース寸法から ceil((n-1)/256))。</summary>
        [DisplayName("Sectors X")]
        [Description("0 = ソース寸法から自動")]
        [ZnProperty]
        public int SectorsX { get; set; }

        [DisplayName("Sectors Z")]
        [Description("0 = ソース寸法から自動")]
        [ZnProperty]
        public int SectorsZ { get; set; }

        /// <summary>高さの倍率(m)。R16/PNG は 0..1 → 0..HeightScale、EXR は R × HeightScale。</summary>
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Height Scale")]
        public partial float HeightScale { get; set; } = 100.0f;

        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Height Offset")]
        public partial float HeightOffset { get; set; }

        /// <summary>ワールド原点(LOD0 セクタ (0,0) の (-x,-z) 角)。</summary>
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Origin X")]
        public partial float OriginX { get; set; }

        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Origin Y")]
        public partial float OriginY { get; set; }

        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Origin Z")]
        public partial float OriginZ { get; set; }

        /// <summary>地表マテリアル層(index = MaterialID)。空 = 層 0 の定数色。</summary>
        [DisplayName("Layers")]
        [ZnProperty]
        public List<TerrainLayer> Layers { get; set; } = new();

        /// <summary>高さソースの元ファイル(bulk[0])。C# は不透明に運ぶだけ。null = 未取り込み(cook 不可)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public AssetBulkData? SourceFile { get; set; }

        /// <summary>マテリアル ID マップ(bulk[1] = PNG 8/16bit グレー、ソースと同寸)。null = 全 0。</summary>
        [Browsable(false)]
        [ZnProperty]
        public AssetBulkData? MaterialIdFile { get; set; }

        /// <summary>取り込み元のファイル名(表示用。再取り込みの手掛かり)。</summary>
        [DisplayName("Heightmap Source")]
        [ReadOnly(true)]
        [ZnProperty]
        public string SourceFileName { get; set; } = string.Empty;

        [DisplayName("Material ID Source")]
        [ReadOnly(true)]
        [ZnProperty]
        public string MaterialIdFileName { get; set; } = string.Empty;

        /// <summary>ハイトマップ取り込み済みか(cook の前提)。</summary>
        [Browsable(false)]
        public bool HasHeightmap => SourceFile != null;
    }
}
