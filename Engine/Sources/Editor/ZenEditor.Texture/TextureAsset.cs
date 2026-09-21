using ZenEditor.Core.Serialization;
using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Image;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Core.Assets
{
    /// <summary>ミップマップ生成方式。</summary>
    public enum MipGenSettings
    {
        FromTextureGroup,
        SimpleAverage,
        Sharpen,
        NoMipmaps,
        /// <summary>
        /// 平均 + アルファカバレッジ保存: 各 mip で「alpha >= しきい値」の比率が mip0 と一致するよう alpha を
        /// スケールする。葉・草・鎖・髪など細いマスクが遠景で痩せて消えるのを防ぐ(Foliage.md M2)。
        /// </summary>
        PreserveAlphaCoverage,
    }

    /// <summary>
    /// サンプラのアドレスモード(アセット既定値)。数値は cooked product
    /// (C++ TextureProduct::addressMode / ResTexture::TextureAddress)の wire 値と一致させる。
    /// マテリアル側の per-sample override(TextureSamplerOverride)が Inherit のときに
    /// ランタイムの bind 時解決でこの値が採用される。Wrap=0 が従来挙動。
    /// </summary>
    public enum TextureAddress
    {
        Wrap = 0,
        Clamp = 1,
        Mirror = 2,
    }

    /// <summary>テクスチャ圧縮方式。</summary>
    public enum TextureCompression
    {
        BaseColor,
        NormalMap,
        /// <summary>Metallic/Roughnessなど</summary>
        PackedMask,
        HDR,
        Uncompressed,
        /// <summary>単チャンネル(高さ/AO/Roughness 単体/マスク)。R だけを BC4 で焼く(リニア)。</summary>
        Grayscale,
    }

    /// <summary>
    /// テクスチャの<b>ソース</b>: import で元ファイルをデコードした
    /// <b>正規化ピクセル</b>(RGBA8・左上原点)+ 寸法/形式。元コンテナ(.tga 等)は保持しない。
    /// BC7/mip はこれを入力に cook が派生する。
    /// 寸法/形式は payload にシリアライズ、ピクセルだけ bulk(別経路)へ。
    /// </summary>
    public sealed class TextureSourceData
    {
        [ZnProperty] public int Width { get; set; }

        [ZnProperty] public int Height { get; set; }

        [ZnProperty] public TextureSourceFormat Format { get; set; }

        /// <summary>正規化ピクセル(RGBA8)。宣言的 bulk スロット(BulkNames "SourceData.Pixels" で束縛)。</summary>
        [ZnProperty]
        public AssetBulkData? Pixels { get; set; }
    }

    /// <summary>
    /// テクスチャアセット(observable)。詳細パネルで編集 → モデルへ write-through。
    /// 表示メタは C# 標準属性([DisplayName]/[Category]/[Description])+ 独自数値範囲([Min]/[Max])。
    /// 編集対象は public 読み書きプロパティ(opt-out: [Browsable(false)])。
    /// 共有オーサリング設定(MipGen/Compression 等)の基底(<see cref="Texture2DAsset"/> /
    /// <see cref="TextureCubeAsset"/> が継承)。ソースの形(正規化ピクセル/元ファイル bytes)は派生が決める。
    /// </summary>
    public partial class TextureAsset : Asset, IAssetWithThumbnail
    {
        public TextureAsset()
        {
            MipGen = MipGenSettings.FromTextureGroup;
            Compression = TextureCompression.BaseColor;
            MaxTextureSize = 0;
            CompressionQuality = 1.0;
        }

        // 識別/パスは編集対象外。
        [Browsable(false)]
        [ZnProperty]
        public string Name { get; set; } = string.Empty;


        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Mip Gen Settings")]
        [Category("Texture")]
        public partial MipGenSettings MipGen { get; set; }

        /// <summary>
        /// PreserveAlphaCoverage のしきい値(マテリアルの Opacity Mask Clip Value と揃える。既定 0.5)。
        /// </summary>
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Alpha Coverage Threshold")]
        [Category("Texture")]
        [Description("Mip Gen = Preserve Alpha Coverage のしきい値(0〜1)。マテリアルのクリップ値と揃える")]
        [Min(0)]
        [Max(1)]
        public partial double AlphaCoverageThreshold { get; set; } = 0.5;

        /// <summary>
        /// テクスチャの<b>役割</b>。cooked フォーマットと<b>色空間の両方</b>がここから決まる
        /// (BaseColor だけが sRGB。NormalMap・PackedMask・HDR・Uncompressed はリニア)。
        /// <para>
        /// sRGB は独立したプロパティにしない。2 つ持つと NormalMap かつ sRGB のような、常に間違いで
        /// しかない組み合わせが表現できてしまう。役割を選べば色空間が付いてくる形にして、不正な状態を
        /// <b>作れなくする</b>のが設計意図(2026-07 決定 / 2026-09 再確認)。
        /// リニアで扱いたい色データ(ライトマップ・LUT・グラデーションランプ等)は
        /// <see cref="TextureCompression.PackedMask"/> を選ぶ — これが「リニアのデータ」役。
        /// </para>
        /// </summary>
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Compression")]
        [Category("Compression")]
        [Description("役割。cooked フォーマットと色空間が決まる(BaseColor のみ sRGB)")]
        public partial TextureCompression Compression { get; set; }

        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Compression Quality")]
        [Category("Compression")]
        [Description("BC7 の符号化強度。1 = 既定の品質、下げるほど cook が速くなり画質が落ちる。BC7 以外の形式には効かない。")]
        [Min(0)]
        [Max(1)]
        public partial double CompressionQuality { get; set; }

        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Max Texture Size")]
        [Category("Texture")]
        [Description("0 で無制限。長辺がこの値以下になるまで半分に縮めてから焼く。2 のべき乗を推奨。")]
        [Min(0)]
        [Max(8192)]
        public partial int MaxTextureSize { get; set; }

        // ソース bulk の形は派生の宣言的スロットが決める(2D=SourceData.Pixels / cube=SourceFile)。
        public virtual byte[]? BuildThumbnail() => null;
    }
}
