using Avalonia.Controls;
using Avalonia.Input;
using ZenEditor.DataTableEditor.ViewModels;

namespace ZenEditor.DataTableEditor.Views
{
    /// <summary>
    /// Data Table エディタのビュー。ロジックは <see cref="DataTableEditorViewModel"/>。ここは XAML バインドで済まない結線だけ:
    /// グリッド上の Delete キー(選択行の削除)。
    /// </summary>
    public partial class DataTableEditorView : UserControl
    {
        public DataTableEditorView()
        {
            InitializeComponent();
            if (this.FindControl<TreeDataGrid>("Grid") is { } grid)
            {
                grid.AddHandler(KeyDownEvent, OnGridKeyDown, Avalonia.Interactivity.RoutingStrategies.Tunnel);
            }
        }

        private DataTableEditorViewModel? ViewModel => DataContext as DataTableEditorViewModel;

        private void OnGridKeyDown(object? sender, KeyEventArgs e)
        {
            // セル編集中(TextBox がフォーカスを持つ)の Delete は文字削除に任せる。
            if (e.Key != Key.Delete || e.KeyModifiers != KeyModifiers.None) { return; }
            if (TopLevel.GetTopLevel(this)?.FocusManager?.GetFocusedElement() is TextBox) { return; }
            DataTableEditorViewModel? vm = ViewModel;
            if (vm == null) { return; }
            vm.RemoveSelectedRowsCommand.Execute(null);
            e.Handled = true;
        }
    }
}
