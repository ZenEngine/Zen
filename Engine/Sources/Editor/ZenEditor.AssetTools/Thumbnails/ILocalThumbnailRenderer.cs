using ZenEditor.Core.Assets;

namespace ZenEditor.AssetTools
{
    /// <summary>エディタ内で描いたサムネイル(RGBA8・sRGB・行優先)。アルファは JPEG 化で市松の上に合成される。</summary>
    public sealed record LocalThumbnail(byte[] Rgba, int Width, int Height);

    /// <summary>
    /// エディタ内(C#)で描けるサムネイルの描き手。3D シーンが要らない型(カーブ等)用で、ランタイムの起動を待たない。
    /// <para>
    /// <see cref="IThumbnailGenerationService"/> が**保存済みのファイル**から読んだ専用インスタンスを渡し、結果を JPEG 化して
    /// Thumbnail セクションへ後書きする(payload は触らない = cook 鮮度に影響しない)。保存のたびに描き直す。
    /// 呼び出しは背景スレッドのことがある(渡すアセットは誰とも共有していない)。
    /// </para>
    /// 実装は機能モジュールが DI に複数登録してよい(型ごとに最初に <see cref="CanRender"/> が真のもの)。
    /// </summary>
    public interface ILocalThumbnailRenderer
    {
        bool CanRender(AssetTypeId typeId);

        /// <summary>描く。描けなければ null。</summary>
        LocalThumbnail? Render(Asset asset);
    }
}
