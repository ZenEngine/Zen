using System.Windows.Input;

namespace ZenEditor.UI
{
    /// <summary>既知のメニュー拡張ポイント ID。プラグインはこれらに項目を追加する。</summary>
    public static class MenuIds
    {
        public const string MainMenu = "MainMenu";
        public const string OutlinerContextMenu = "Outliner.ContextMenu";
        public const string ContentBrowserContextMenu = "ContentBrowser.ContextMenu";

        /// <summary>詳細パネル「+ コンポーネントを追加」のメニュー木(AddComponentMenu のパスで階層化。文脈 Source = DetailPanelViewModel)。</summary>
        public const string DetailPanelAddComponentMenu = "DetailPanel.AddComponent";

        /// <summary>MainMenu ▸ Entity ▸ Create with Component のメニュー木(同じ階層)。</summary>
        public const string EntityCreateWithComponentMenu = "MainMenu/Entity/Create";
    }

    /// <summary>
    /// メニューへ追加する 1 項目の宣言。項目はもう「何をするか」を持たず、
    /// <see cref="CommandId"/> で <see cref="ICommandRegistry"/> のコマンドを参照する（配置の宣言に純化）。
    /// <see cref="SubMenuId"/> 指定でサブメニューを開く項目になる。
    /// </summary>
    public sealed class MenuItemEntry
    {
        /// <summary>メニュー内での配置の同一性（重複追加の上書き等に使う）。</summary>
        public required string Id { get; init; }

        /// <summary>実行するコマンド。葉項目はこれを指す。サブメニュー項目では null。</summary>
        public string? CommandId { get; init; }

        /// <summary>
        /// 動的生成された葉項目の直接アクション(グローバルな CommandId を持たない項目用)。
        /// 設定時は <see cref="CommandId"/> より優先。開いた時に列挙する New Asset 等に使う。
        /// </summary>
        public System.Action<CommandContext>? Execute { get; init; }

        /// <summary>サブメニューを開く場合の対象メニュー ID。</summary>
        public string? SubMenuId { get; init; }

        /// <summary>表示ラベル。null ならコマンドの Title を使う。</summary>
        public string? Label { get; init; }

        /// <summary>表示アイコン。null ならコマンドの Icon を使う。</summary>
        public string? Icon { get; init; }

        /// <summary>同一メニュー内のグルーピング。セクション境界に区切り線が入る。</summary>
        public string Section { get; init; } = "Default";

        /// <summary>セクション内・セクション間の並び順（小さいほど先）。</summary>
        public int Order { get; init; }

        /// <summary>項目自体の表示可否（配置レベルの絞り込み。コマンドの CanExecute とは別）。</summary>
        public System.Func<CommandContext, bool>? IsVisible { get; init; }

        /// <summary>
        /// チェック可能項目の現在値(トグルメニュー用)。非 null にすると UI がチェックボックス表示になる。
        /// 実行(コマンド)側がトグルを行い、メニュー再構築で表示へ反映される(状態の真実はコマンド側)。
        /// </summary>
        public System.Func<CommandContext, bool>? IsChecked { get; init; }
    }

    /// <summary>ビルド済みメニュー（UI が描画に使う中立表現）。</summary>
    public sealed class MenuNode
    {
        public string Label { get; init; } = string.Empty;
        public string? Icon { get; init; }
        /// <summary>
        /// 区切り。<see cref="Label"/> が空でなければセクションの見出し(区切り線の位置にカテゴリ名を出す)。
        /// 見出しも区切りなので押せない・検索や項目数には数えない。
        /// </summary>
        public bool IsSeparator { get; init; }
        public bool IsEnabled { get; init; } = true;
        public ICommand? Command { get; init; }

        /// <summary>チェック可能項目の現在値(null = 非チェック項目=通常表示)。</summary>
        public bool? IsChecked { get; init; }

        /// <summary>
        /// チェック状態の読み直し(開いたまま切り替えたときに表示を真実へ合わせる。null なら <see cref="IsChecked"/> の固定値)。
        /// チェック項目は押してもメニューを閉じない(<c>ZenEditor.Controls.CheckMenuItem</c>)。
        /// </summary>
        public System.Func<bool>? ReadIsChecked { get; init; }

        /// <summary>ショートカット表示（中立 chord）。UI 層が KeyGesture へ変換して右寄せ表示する。</summary>
        public KeyChord? InputGesture { get; init; }

        public IReadOnlyList<MenuNode> Children { get; init; } = System.Array.Empty<MenuNode>();

        public static MenuNode Separator { get; } = new() { IsSeparator = true };

        /// <summary>セクションの見出し(<see cref="IsSeparator"/> かつ <see cref="Label"/> = 見出し文字)。</summary>
        public static MenuNode SectionHeader(string title) => new() { IsSeparator = true, Label = title };

        /// <summary>見出し付きの区切りか。</summary>
        public bool IsSectionHeader => IsSeparator && Label.Length > 0;
    }

    /// <summary>
    /// フォーカス/右クリック対象のパネル(その DataContext)が実装すると、
    /// コマンド実行文脈(<c>CommandContext.Selection</c>)へ<b>自分の選択</b>を供給できる。
    /// 右クリックメニューもキーボードショートカットも同じこの口から選択を得る。
    /// ドメイン選択(シーン等)は <c>ISelectionService</c>、UI ローカル選択(タイル/ツリー項目)はこちら。
    /// </summary>
    public interface ISelectionSource
    {
        IReadOnlyList<object> GetSelectedItems();
    }
}
