using System.Collections.Generic;
using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Placement.Model
{
    /// <summary>風プロファイル(§5.1 windProfile)。</summary>
    public enum VegetationWindProfile : byte { Trees = 0, Plants = 1, Grasses = 2, Special = 3 }

    /// <summary>
    /// 植生セット = 何が生えるか(配置レイヤーの束。Docs/Design/ProceduralLandscape.md §5.1)。
    /// 「どこに生えるか」の意味 = バイオーム(森・湿地…)はプロジェクトのバイオーム表(<c>ZenEditor.Terrain.TerrainBiomes</c>)が持ち、
    /// 植生セットは <see cref="Biome"/> で名前を指すだけ(同じバイオームに複数のセットを重ねられる)。
    /// 型の正典名は保存互換のため "Zen.Biome" のまま(旧名 BiomeAsset。ランタイムの ResBiome / BiomeComponent も同じ理由で据え置き)。
    /// </summary>
    [AssetType("Zen.Biome")]
    public sealed partial class VegetationSetAsset : Asset
    {
        [ObservableProperty]
        [ZnProperty]
        public partial string Name { get; set; } = "Vegetation Set";

        /// <summary>
        /// 生えるバイオーム(バイオーム表の名前)。空 = どこでも。cook で表の格納層 + ID へ解決する
        /// (無い名前は cook エラー = 黙って「どこでも」に落とさない)。エディタでは表の名前から選ぶ。
        /// </summary>
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Biome")]
        public partial string Biome { get; set; } = string.Empty;

        /// <summary>ティント(暫定: 将来 ColorGradient に置換。今は識別子だけ運ぶ)。</summary>
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Color Ramp")]
        public partial string ColorRamp { get; set; } = string.Empty;

        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Wind Profile")]
        public partial VegetationWindProfile WindProfile { get; set; } = VegetationWindProfile.Trees;

        /// <summary>配置レイヤー(順序 = recipe のレイヤー index)。</summary>
        [DisplayName("Layers")]
        [ZnProperty]
        public List<PlacementLayerDefinition> Layers { get; set; } = new();
    }
}
