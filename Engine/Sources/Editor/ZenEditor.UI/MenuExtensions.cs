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

        public static void SetContextMenuId(Control control, string? value) =>
            control.SetValue(ContextMenuIdProperty, value);

        public static string? GetContextMenuId(Control control) =>
            control.GetValue(ContextMenuIdProperty);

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

                IReadOnlyList<object> selection = (control.DataContext as IMenuContextProvider)?.GetSelectedItems()
                    ?? Array.Empty<object>();

                var ctx = new CommandContext
                {
                    Source = control.DataContext,
                    Selection = selection,
                    Services = EditorUI.Services!,
                    Keys = EditorUI.ContextKeys?.Snapshot() ?? ContextSnapshot.Empty,
                    Clipboard = new AvaloniaClipboard(() => TopLevel.GetTopLevel(control)?.Clipboard),
                };

                IReadOnlyList<MenuNode> nodes = menus.Build(menuId!, ctx);
                if (nodes.Count == 0)
                {
                    args.Cancel = true;
                    return;
                }

                contextMenu.ItemsSource = AvaloniaMenuFactory.BuildItems(nodes);
            };

            control.ContextMenu = contextMenu;
        }
    }
}
