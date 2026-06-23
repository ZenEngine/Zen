using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Image;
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
    /// テクスチャの<b>ソース</b>(UE の FTextureSource 風): import で元ファイルをデコードした
    /// <b>正規化ピクセル</b>(RGBA8・左上原点)+ 寸法/形式。元コンテナ(.tga 等)は保持しない。
    /// BC7/mip はこれを入力に cook が派生する。
    /// 寸法/形式は payload にシリアライズ、ピクセルだけ bulk(別経路)へ。
    /// </summary>
    public sealed class TextureSourceData
    {
        public int Width { get; set; }

        public int Height { get; set; }

        public TextureSourceFormat Format { get; set; }

        /// <summary>正規化ピクセル(RGBA8)。AssetBulkData は payload から自動除外され bulk へ。</summary>
        public AssetBulkData? Pixels { get; set; }
    }

    /// <summary>
    /// テクスチャアセット(observable)。詳細パネルで編集 → モデルへ write-through。
    /// 表示メタは C# 標準属性([DisplayName]/[Category]/[Description])+ 独自数値範囲([Min]/[Max])。
    /// 編集対象は public 読み書きプロパティ(opt-out: [Browsable(false)])。
    /// 派生のため非 sealed(<see cref="Texture2DAsset"/> が継承)。
    /// </summary>
    public partial class TextureAsset : ObservableObject, IAsset, IAssetWithSourceBulk, IAssetWithThumbnail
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

        [Browsable(false)]
        public TextureSourceData? SourceData { get; set; }

        // bulk マーカー。正規化ピクセル(生)をそのまま返す。寸法/形式は payload 側にシリアライズ済み。
        // get-only なので serializer のプロパティ走査からも除外される(bulk は別経路)。
        public AssetBulkData? SourceBulk => SourceData?.Pixels;

        // read 時にピクセル bulk を差し戻す。寸法/形式は payload から復元済みなので Pixels だけ繋ぐ。
        public void AttachSourceBulk(AssetBulkData bulk)
        {
            SourceData ??= new TextureSourceData();
            SourceData.Pixels = bulk;
        }

        // サムネイル: ソースの正規化ピクセルをアスペクト維持で縮小する。
        public byte[]? BuildThumbnail()
        {
            if (SourceData is not { Width: > 0, Height: > 0, Pixels: { } pixels })
            {
                return null;
            }
            byte[] rgba = pixels.Load();
            if (rgba.Length < SourceData.Width * SourceData.Height * 4)
            {
                return null;
            }
            return ZenEditor.Image.Thumbnail.FromRgba(rgba, SourceData.Width, SourceData.Height);
        }
    }
}
