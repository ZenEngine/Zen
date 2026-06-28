using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Markup.Xaml;
using ZenEditor.App.ViewModels;

namespace ZenEditor.App.Views
{
    public partial class ComponentHierarchyView : UserControl
    {
        private IReadOnlyList<ComponentNodeViewModel> _draggedItems = new List<ComponentNodeViewModel>();

        public ComponentHierarchyView()
        {
            InitializeComponent();
        }

        // ドラッグ開始: 対象ノードを覚えておく。
        private void OnRowDragStarted(object? sender, TreeDataGridRowDragStartedEventArgs e)
        {
            _draggedItems = e.Models.OfType<ComponentNodeViewModel>().ToList();
        }

        // ドラッグ中: Model 層の検証に応じてドロップ可否(エフェクト)を出す。
        private void OnRowDragOver(object? sender, TreeDataGridRowDragEventArgs e)
        {
            var target = e.TargetRow?.Model as ComponentNodeViewModel;
            if (DataContext is not ComponentHierarchyViewModel vm || !vm.CanDrop(_draggedItems, target, e.Position))
            {
                e.Inner.DragEffects = DragDropEffects.None;
            }
        }

        // ドロップ: TreeDataGrid 既定の移動を抑止し、Model 経由でコミットする。
        private void OnRowDrop(object? sender, TreeDataGridRowDragEventArgs e)
        {
            e.Handled = true; // 既定の自動移動をさせない
            var target = e.TargetRow?.Model as ComponentNodeViewModel;
            if (DataContext is ComponentHierarchyViewModel vm)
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
