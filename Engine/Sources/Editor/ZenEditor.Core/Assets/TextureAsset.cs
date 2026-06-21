using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Core.Assets
{
    public enum TextureAddress
    {
    }

    /// <summary>ミップマップ生成方式(UE の TextureMipGenSettings 風)。</summary>
    public enum MipGenSettings
    {
        FromTextureGroup,
        SimpleAverage,
        Sharpen,
        NoMipmaps,
    }

    /// <summary>テクスチャ圧縮方式。</summary>
    public enum TextureCompression
    {
        Default,
        NormalMap,
        HDR,
        Uncompressed,
    }

    /// <summary>
    /// テクスチャアセット(observable)。詳細パネルで編集 → モデルへ write-through。
    /// 表示メタは C# 標準属性([DisplayName]/[Category]/[Description])+ 独自数値範囲([Min]/[Max])。
    /// 編集対象は public 読み書きプロパティ(opt-out: [Browsable(false)])。
    /// 派生のため非 sealed(<see cref="Texture2DAsset"/> が継承)。
    /// </summary>
    public partial class TextureAsset : ObservableObject, IAsset
    {
        public TextureAsset()
        {
            SRGB = true;
            MipGen = MipGenSettings.FromTextureGroup;
            Compression = TextureCompression.Default;
            MaxTextureSize = 0;
            CompressionQuality = 1.0;
        }

        // 識別/パスは編集対象外。
        [Browsable(false)]
        public string Name { get; set; } = string.Empty;

        [ObservableProperty]
        [DisplayName("sRGB")]
        [Category("Texture")]
        [Description("カラーを sRGB として扱う(アルベド等は ON、法線/データは OFF)。")]
        public partial bool SRGB { get; set; }

        [ObservableProperty]
        [DisplayName("Mip Gen Settings")]
        [Category("Texture")]
        public partial MipGenSettings MipGen { get; set; }

        [ObservableProperty]
        [DisplayName("Compression")]
        [Category("Compression")]
        public partial TextureCompression Compression { get; set; }

        [ObservableProperty]
        [DisplayName("Compression Quality")]
        [Category("Compression")]
        [Min(0)]
        [Max(1)]
        public partial double CompressionQuality { get; set; }

        [ObservableProperty]
        [DisplayName("Max Texture Size")]
        [Category("Texture")]
        [Description("0 で無制限。2 のべき乗を推奨。")]
        [Min(0)]
        [Max(8192)]
        public partial int MaxTextureSize { get; set; }
    }
}
