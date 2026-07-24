using System.ComponentModel;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>キューブテクスチャのソース形式(元ファイルのコンテナ。デコードは cook 側 native)。</summary>
    public enum TextureCubeSourceFormat : byte
    {
        HdrFile = 1, // Radiance .hdr
        ExrFile = 2, // OpenEXR .exr
    }

    /// <summary>
    /// キューブテクスチャ(環境マップ)のオーサリングアセット(<see cref="TextureAsset"/> 派生 —
    /// Compression 等の共有設定は基底)。ソースは equirect(パノラマ)の**元ファイルそのもの**
    /// (.hdr/.exr バイト列)を bulk[0] に保持する — C# は HDR/EXR をデコードしない(UE が source art を
    /// 保持するのと同型。デコード+equirect→cube 変換+mips+BC6H は cook 側 native = Zen-TextureCooker --cube)。
    /// product は ZPRB TextureCubeProduct(既定 BC6H。Compression=Uncompressed で RGBA16F)。
    /// </summary>
    // wire ID は native の kTextureCubeAssetTypeId(TextureCook/TextureProduct.h)と一致させる。"TEXC"。
    [AssetType(0x43584554u)]
    public sealed class TextureCubeAsset : TextureAsset
    {
        public TextureCubeAsset()
        {
            Compression = TextureCompression.HDR; // 既定 = BC6H(Uncompressed で RGBA16F にオプトアウト)
        }

        /// <summary>元ファイルのコンテナ形式(拡張子から import 時に確定)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public TextureCubeSourceFormat SourceFormat { get; set; } = TextureCubeSourceFormat.HdrFile;

        /// <summary>cube face 1 辺のピクセル数(2 の冪)。0 = 自動(equirect 高さ/2 から決定)。</summary>
        [DisplayName("Face Size")]
        [Description("キューブ面 1 辺のピクセル数(2 の冪)。0 = 自動(ソース高さ/2)")]
        [ZnProperty]
        public int FaceSize { get; set; }

        // 元ファイル(.hdr/.exr)のバイト列。C# は不透明に運ぶだけ(デコードは cook 側 native)。
        [Browsable(false)]
        public AssetBulkData? SourceFile { get; set; }

        public override AssetBulkData? SourceBulk => SourceFile;

        public override void AttachSourceBulk(AssetBulkData bulk) => SourceFile = bulk;
    }
}
