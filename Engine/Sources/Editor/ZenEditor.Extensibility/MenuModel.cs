using System.Windows.Input;

namespace ZenEditor.Extensibility
{
    /// <summary>既知のメニュー拡張ポイント ID。プラグインはこれらに項目を追加する。</summary>
    public static class MenuIds
    {
        public const string MainMenu = "MainMenu";
        public const string OutlinerContextMenu = "Outliner.ContextMenu";
        public const string ContentBrowserContextMenu = "ContentBrowser.ContextMenu";
    }

    /// <summary>メニュー項目が実行される際に渡される文脈情報。</summary>
    public sealed class MenuContext
    {
        public object? Source { get; init; }
        public IReadOnlyList<object> Selection { get; init; } = Array.Empty<object>();
        public IServiceProvider Services { get; init; } = null!;
    }

    /// <summary>
    /// プラグイン/本体がメニューへ追加する 1 項目の宣言。
    /// <see cref="SubMenuId"/> を指定するとサブメニューを開く項目になる。
    /// </summary>
    public sealed class MenuItemEntry
    {
        public required string Id { get; init; }
        public required string Label { get; init; }

        /// <summary>同一メニュー内のグルーピング。セクション境界に区切り線が入る。</summary>
        public string Section { get; init; } = "Default";

        /// <summary>セクション内・セクション間の並び順（小さいほど先）。</summary>
        public int Order { get; init; }

        /// <summary>任意のアイコン（グリフ文字 or パスデータ）。</summary>
        public string? Icon { get; init; }

        /// <summary>サブメニューを開く場合の対象メニュー ID。</summary>
        public string? SubMenuId { get; init; }

        public Action<MenuContext>? Execute { get; init; }
        public Func<MenuContext, bool>? CanExecute { get; init; }
        public Func<MenuContext, bool>? IsVisible { get; init; }
    }

    /// <summary>ビルド済みメニュー（UI が描画に使う中立表現）。</summary>
    public sealed class MenuNode
    {
        public string Label { get; init; } = string.Empty;
        public string? Icon { get; init; }
        public bool IsSeparator { get; init; }
        public bool IsEnabled { get; init; } = true;
        public ICommand? Command { get; init; }
        public IReadOnlyList<MenuNode> Children { get; init; } = Array.Empty<MenuNode>();

        public static MenuNode Separator { get; } = new() { IsSeparator = true };
    }

    /// <summary>
    /// 右クリック対象のコントロール（その DataContext）が実装すると、
    /// コンテキストメニュー構築時に選択情報を供給できる。
    /// </summary>
    public interface IMenuContextProvider
    {
        IReadOnlyList<object> GetSelectedItems();
    }
}
