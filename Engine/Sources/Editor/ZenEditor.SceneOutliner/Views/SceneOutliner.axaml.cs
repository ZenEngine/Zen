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

        public SceneOutliner()
        {
            InitializeComponent();
        }

        // F2 で選択中の単一アイテムをインライン リネーム開始する。
        private void OnTreeKeyDown(object? sender, KeyEventArgs e)
        {
            if (e.Key == Key.F2 &&
                DataContext is SceneOutlinerViewModel vm &&
                vm.SelectedItems.Count == 1)
            {
                vm.SelectedItems[0].BeginRename();
                e.Handled = true;
            }
        }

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
