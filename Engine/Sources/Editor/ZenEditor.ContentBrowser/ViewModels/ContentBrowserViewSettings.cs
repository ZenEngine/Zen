using ZenEditor.Settings;

namespace ZenEditor.ContentBrowser.ViewModels
{
    /// <summary>コンテンツブラウザのサムネイルの大きさ(タイルの画像 / リストの行の画像)。</summary>
    public enum AssetThumbnailSize
    {
        Small,
        Medium,
        Large,
        Huge,
    }

    /// <summary>
    /// コンテンツブラウザの表示設定(表示形式・サムネイルの大きさ)。見る人ごとの好みなのでユーザー層に保存し、
    /// 次に開いたときも同じ見た目にする。メニュー「表示 ▾」で変える(Preferences には出さない)。
    /// </summary>
    [SettingsFile(SettingsFileType.PerUser)]
    public sealed class ContentBrowserViewSettings
    {
        /// <summary>false = タイル / true = リスト。</summary>
        public bool IsListView { get; set; }

        public AssetThumbnailSize ThumbnailSize { get; set; } = AssetThumbnailSize.Medium;
    }
}
