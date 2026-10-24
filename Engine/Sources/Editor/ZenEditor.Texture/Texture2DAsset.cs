
using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    // wire 型 ID を明示して C++ ランタイム(kTexture2DAssetTypeId)と一致させる。'TEX2'。
    [AssetType("Zen.Texture2D")]
    public partial class Texture2DAsset : TextureAsset
    {
        [Browsable(false)]
        [ZnProperty]
        public TextureSourceData? SourceData { get; set; }

        // アドレスモードは 2D 専用(キューブは環境マップ用途 = 方向サンプルで概念が合わないため基底に置かない)。
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Address Mode")]
        [Category("Texture")]
        [Description("サンプラのアドレスモード既定値。マテリアル側の Sampler Override が Inherit のとき採用される。")]
        public partial TextureAddress AddressMode { get; set; } // 既定 = Wrap(enum 0 = 従来挙動)

        // 緑チャネル反転(cook 時に G = 1 - G)。エンジンの接線空間は DirectX 流(+Y = 画像の下向き = UV の +V)なので、
        // +Y = 画像の上向き(OpenGL 流。glTF の法線マップもこれ)の法線マップはこれを立てる。ソースのピクセルは変えない。
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Flip Green Channel")]
        [Category("Texture")]
        [Description("cook 時に緑チャネルを反転する(OpenGL 流の法線マップを DirectX 流へ)。ビューアの表示にも反映される。HDR(BC6H)には効かない。")]
        public partial bool FlipGreenChannel { get; set; }

        // bulk は宣言的スロット "SourceData.Pixels"(AssetBulkMap がネストを辿って束縛する)。

        // サムネイル: ソースの正規化ピクセルをアスペクト維持で縮小する。
        public override byte[]? BuildThumbnail()
        {
            if (SourceData is not { Width: > 0, Height: > 0, Pixels: { } pixels })
            {
                return null;
            }
            // ソースは元の深度/チャンネル数のまま格納されている。サムネイルは表示用なので RGBA8 へ畳む。
            byte[] source = pixels.Load();
            int bytesPerPixel = ZenEditor.Image.TextureSourceFormatInfo.BytesPerPixel(SourceData.Format);
            if (source.Length < (long)SourceData.Width * SourceData.Height * bytesPerPixel)
            {
                return null;
            }
            byte[] rgba = ZenEditor.Image.ImageConvert.ToRgba8(
                source, SourceData.Width, SourceData.Height, SourceData.Format);
            return ZenEditor.Image.Thumbnail.FromRgba(rgba, SourceData.Width, SourceData.Height);
        }
    }
}
