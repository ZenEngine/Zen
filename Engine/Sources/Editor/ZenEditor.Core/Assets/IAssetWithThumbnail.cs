namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// アセットのサムネイル(プレビュー画像)を提供する型が実装する。serializer は型を知らずに
    /// このマーカー経由でサムネ blob を取り出し、.znasset の Thumbnail セクションへ焼く。null=サムネ無し。
    /// 生成方式は型ごと(テクスチャ=ソース縮小、将来メッシュ/マテリアル=プレビュー描画)。
    /// </summary>
    public interface IAssetWithThumbnail
    {
        /// <summary>サムネイル blob(<see cref="ZenEditor.Image.Thumbnail"/> 形式)を生成する。無ければ null。</summary>
        byte[]? BuildThumbnail();
    }
}
