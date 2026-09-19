using System.Collections.Generic;
using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Placement.Model
{
    /// <summary>風プロファイル(§5.1 windProfile)。</summary>
    public enum BiomeWindProfile : byte { Trees = 0, Plants = 1, Grasses = 2, Special = 3 }

    /// <summary>
    /// バイオーム定義(Docs/Design/ProceduralLandscape.md §5.1)。配置レイヤーの束 + 重なりの優先度 + 境界ブレンド。
    /// 領域(ボリューム/スプライン/ペイント)は cook で WorldData Biome 層へ焼く(ここには持たない)。
    /// </summary>
    [AssetType("Zen.Biome")]
    public sealed partial class BiomeAsset : Asset
    {
        [ObservableProperty]
        [ZnProperty]
        public partial string Name { get; set; } = "Biome";

        /// <summary>重なりの解決(大きいほど勝つ)。</summary>
        [ObservableProperty]
        [ZnProperty]
        public partial int Priority { get; set; }

        /// <summary>境界ブレンド幅(m)。</summary>
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Blend Range")]
        public partial float BlendRange { get; set; } = 8.0f;

        /// <summary>境界ノイズの強さ(0..1)。</summary>
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Blend Noise")]
        public partial float BlendNoise { get; set; } = 0.5f;

        /// <summary>ティント(暫定: 将来 ColorGradient に置換。今は識別子だけ運ぶ)。</summary>
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Color Ramp")]
        public partial string ColorRamp { get; set; } = string.Empty;

        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Wind Profile")]
        public partial BiomeWindProfile WindProfile { get; set; } = BiomeWindProfile.Trees;

        /// <summary>配置レイヤー(順序 = recipe のレイヤー index)。</summary>
        [DisplayName("Layers")]
        [ZnProperty]
        public List<PlacementLayerDefinition> Layers { get; set; } = new();
    }
}
