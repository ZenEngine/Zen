
using System.ComponentModel;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    // wire 型 ID を明示して C++ ランタイム(kTexture2DAssetTypeId)と一致させる。'TEX2'。
    [AssetType(0x32584554u)]
    public class Texture2DAsset : TextureAsset
    {
        [Browsable(false)]
        [ZnProperty]
        public TextureSourceData? SourceData { get; set; }

        // bulk マーカー。正規化ピクセル(生)をそのまま返す。寸法/形式は payload 側にシリアライズ済み。
        // get-only なので serializer のプロパティ走査からも除外される(bulk は別経路)。
        public override AssetBulkData? SourceBulk => SourceData?.Pixels;

        // read 時にピクセル bulk を差し戻す。寸法/形式は payload から復元済みなので Pixels だけ繋ぐ。
        public override void AttachSourceBulk(AssetBulkData bulk)
        {
            SourceData ??= new TextureSourceData();
            SourceData.Pixels = bulk;
        }

        // サムネイル: ソースの正規化ピクセルをアスペクト維持で縮小する。
        public override byte[]? BuildThumbnail()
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
