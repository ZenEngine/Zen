using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Markup.Xaml;
using ZenEditor.SceneOutliner.ViewModels;

namespace ZenEditor.SceneOutliner.Views
{
    public partial class SceneOutliner : UserControl
    {
        private IReadOnlyList<AbstractSceneOutlinerTreeItem> _draggedItems =
            new List<AbstractSceneOutlinerTreeItem>();

        private SceneOutlinerViewModel? _vm;

        public SceneOutliner()
        {
            InitializeComponent();
            DataContextChanged += OnDataContextChanged;
        }

        private void OnDataContextChanged(object? sender, System.EventArgs e)
        {
            if (_vm != null)
            {
                _vm.ScrollToRowRequested -= OnScrollToRowRequested;
            }
            _vm = DataContext as SceneOutlinerViewModel;
            if (_vm != null)
            {
                _vm.ScrollToRowRequested += OnScrollToRowRequested;
            }
        }

        // 外部選択(ランタイムのピッキング等)で選ばれた行を表示領域へ。祖先展開直後のレイアウト確定後に実行する。
        private void OnScrollToRowRequested(int rowIndex)
        {
            Avalonia.Threading.Dispatcher.UIThread.Post(() =>
            {
                this.FindControl<TreeDataGrid>("Tree")?.RowsPresenter?.BringIntoView(rowIndex);
            }, Avalonia.Threading.DispatcherPriority.Background);
        }

        // リネーム(F2)は中央のコマンド/キーマップ(Outliner.Rename)へ統一。InputManager が
        // フォーカススコープ(ui:InputScope.Name="Outliner")を見て発火するため、ここでは扱わない。

        // ドラッグ開始: 対象アイテムを覚えておく。
        private void OnRowDragStarted(object? sender, TreeDataGridRowDragStartedEventArgs e)
        {
            _draggedItems = e.Models.OfType<AbstractSceneOutlinerTreeItem>().ToList();
        }

        // ドラッグ中: Model 層の検証に応じてドロップ可否(エフェクト)を出す。
        private void OnRowDragOver(object? sender, TreeDataGridRowDragEventArgs e)
        {
            var target = e.TargetRow?.Model as AbstractSceneOutlinerTreeItem;
            if (DataContext is not SceneOutlinerViewModel vm || !vm.CanDrop(_draggedItems, target, e.Position))
            {
                e.Inner.DragEffects = DragDropEffects.None;
            }
        }

        // ドロップ: TreeDataGrid 既定の移動を抑止し、Model 経由でコミットする。
        private void OnRowDrop(object? sender, TreeDataGridRowDragEventArgs e)
        {
            e.Handled = true; // 既定の自動移動をさせない
            var target = e.TargetRow?.Model as AbstractSceneOutlinerTreeItem;
            if (DataContext is SceneOutlinerViewModel vm)
            {
                vm.PerformDrop(_draggedItems, target, e.Position);
            }
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
