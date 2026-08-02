using System.Threading.Tasks;
using Avalonia.Media.Imaging;
using ZenEditor.Core.Assets;

namespace ZenEditor.UI.Services
{
    /// <summary>
    /// アセットのサムネイル(.znasset の Thumbnail セクション=JPEG)を <see cref="AssetId"/> から取得する共有サービス。
    /// 実体は LRU キャッシュ + 背景デコード。ContentBrowser・マテリアルエディタ等が共有する(実装1つ・キャッシュはアプリ共通)。
    /// </summary>
    public interface IThumbnailService
    {
        /// <summary>id のサムネイルを返す(未生成/解決不可/フォルダ等は null)。デコードは背景スレッド。</summary>
        Task<Bitmap?> GetAsync(AssetId id);

        /// <summary>再インポート等で内容が変わった id をキャッシュから捨てる(次回再デコード)。</summary>
        void Invalidate(AssetId id);

        /// <summary>
        /// <see cref="Invalidate"/> の通知(任意スレッド。UI 側でマーシャリングすること)。
        /// 表示側(ContentBrowser のタイル等)はこれを受けて該当 id のサムネを取り直す。
        /// </summary>
        event System.Action<AssetId>? Invalidated;
    }
}
