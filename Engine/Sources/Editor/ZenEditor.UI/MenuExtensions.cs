using Avalonia;
using Avalonia.Controls;
using ZenEditor.Extensibility;

namespace ZenEditor.UI
{
    /// <summary>
    /// 任意のコントロールに拡張ポイント ID を紐づけ、開く直前に
    /// <see cref="IMenuService"/> からコンテキストメニューを構築する添付ビヘイビア。
    /// 使い方: <c>ui:MenuExtensions.ContextMenuId="Outliner.ContextMenu"</c>
    /// </summary>
    public static class MenuExtensions
    {
        public static readonly AttachedProperty<string?> ContextMenuIdProperty =
            AvaloniaProperty.RegisterAttached<Control, string?>(
                "ContextMenuId", typeof(MenuExtensions));

        /// <summary>
        /// このコントロールのコンテキストメニューにおける検索行の表示閾値
        /// (総項目数がこの値<b>超過</b>で表示)。既定 = <see cref="MenuSearch.DefaultThreshold"/>。
        /// <c>ui:MenuExtensions.SearchThreshold="0"</c> で(空でなければ)常時表示。
        /// </summary>
        public static readonly AttachedProperty<int> SearchThresholdProperty =
            AvaloniaProperty.RegisterAttached<Control, int>(
                "SearchThreshold", typeof(MenuExtensions), MenuSearch.DefaultThreshold);

        public static void SetContextMenuId(Control control, string? value) =>
            control.SetValue(ContextMenuIdProperty, value);

        public static string? GetContextMenuId(Control control) =>
            control.GetValue(ContextMenuIdProperty);

        public static void SetSearchThreshold(Control control, int value) =>
            control.SetValue(SearchThresholdProperty, value);

        public static int GetSearchThreshold(Control control) =>
            control.GetValue(SearchThresholdProperty);

        static MenuExtensions()
        {
            ContextMenuIdProperty.Changed.AddClassHandler<Control>(OnContextMenuIdChanged);
        }

        private static void OnContextMenuIdChanged(Control control, AvaloniaPropertyChangedEventArgs e)
        {
            var menuId = e.GetNewValue<string?>();
            if (string.IsNullOrEmpty(menuId))
            {
                control.ContextMenu = null;
                return;
            }

            var contextMenu = new ContextMenu();
            contextMenu.Opening += (_, args) =>
            {
                IMenuService? menus = EditorUI.Menus;
                if (menus == null)
                {
                    args.Cancel = true;
                    return;
                }

                IReadOnlyList<object> selection = (control.DataContext as ISelectionSource)?.GetSelectedItems()
                    ?? Array.Empty<object>();

                var ctx = new CommandContext
                {
                    Source = control.DataContext,
                    Selection = selection,
                    Keys = EditorUI.ContextKeys?.Snapshot() ?? ContextSnapshot.Empty,
                    Clipboard = new AvaloniaClipboard(() => TopLevel.GetTopLevel(control)?.Clipboard),
                };

                IReadOnlyList<MenuNode> nodes = menus.Build(menuId!, ctx);
                if (nodes.Count == 0)
                {
                    args.Cancel = true;
                    return;
                }

                // 項目数が閾値超過なら先頭に検索欄が入る(閾値は SearchThreshold で使用箇所ごとに上書き可)。
                contextMenu.ItemsSource =
                    AvaloniaMenuFactory.BuildItemsWithSearch(nodes, GetSearchThreshold(control));
            };

            control.ContextMenu = contextMenu;
        }
    }
}
