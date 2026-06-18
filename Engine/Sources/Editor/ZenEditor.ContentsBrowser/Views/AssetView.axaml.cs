using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;
using ZenEditor.ContentsBrowser.ViewModels;

namespace ZenEditor.ContentsBrowser.Views
{
    public partial class AssetView : UserControl
    {
        public AssetView()
        {
            InitializeComponent();
        }

        private void OnItemDoubleTapped(object? sender, TappedEventArgs e)
        {
            // ダブルクリックされたアイテム（フォルダ or アセット）を実行する。
            if (e.Source is StyledElement element &&
                element.DataContext is AssetViewItem item &&
                DataContext is AssetViewModel viewModel)
            {
                viewModel.ActivateItem(item);
                e.Handled = true;
            }
        }

        // ===== インライン リネーム。F2 で開始。確定/取消/フォーカス処理は InlineEditTextBox 側。 =====

        private void OnListKeyDown(object? sender, KeyEventArgs e)
        {
            if (e.Key == Key.F2 && sender is ListBox lb && lb.SelectedItem is AssetViewItem item)
            {
                (DataContext as AssetViewModel)?.BeginRename(item);
                e.Handled = true;
            }
        }

        // Enter / フォーカスアウト / 外側クリックで確定。
        private void OnRenameCommitted(object? sender, RoutedEventArgs e)
        {
            if (sender is Control c && c.DataContext is AssetViewItem item)
            {
                // フォーカスイベント中にコレクションを差し替えると不安定なので次サイクルで確定する。
                Dispatcher.UIThread.Post(() => (DataContext as AssetViewModel)?.OnRenameCommitted(item));
            }
        }

        // Esc で取消。
        private void OnRenameCancelled(object? sender, RoutedEventArgs e)
        {
            if (sender is Control c && c.DataContext is AssetViewItem item)
            {
                (DataContext as AssetViewModel)?.OnRenameCancelled(item);
            }
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
