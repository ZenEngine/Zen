using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Models.TreeDataGrid;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.VisualTree;

namespace ZenEditor.UI.Controls
{
    /// <summary>
    /// 階層 <see cref="TreeDataGrid"/> に「SHIFT + エクスパンダのクリック = 部分木ごと開閉」を足す
    /// (TreeView 一般の作法)。添付プロパティにしていないのは、再帰の入口
    /// <see cref="HierarchicalTreeDataGridSource{TModel}.ExpandCollapseRecursive(HierarchicalRow{TModel}, Func{TModel, bool})"/>
    /// がモデル型つきで、<see cref="TreeDataGrid.Source"/>(非ジェネリック)からは型を知らずに呼べないため。
    /// View の code-behind から <see cref="Attach{TModel}"/> を 1 回呼ぶ。
    /// </summary>
    public static class TreeDataGridSubtreeToggle
    {
        /// <summary>
        /// <paramref name="grid"/> にハンドラを取り付ける。<paramref name="source"/> はそのグリッドに
        /// 結ばれている階層ソース。戻り値を <see cref="IDisposable.Dispose"/> すると取り外せる
        /// (View が使い捨てなら破棄しなくてよい ── ハンドラはグリッドと同じ寿命)。
        /// </summary>
        public static IDisposable Attach<TModel>(
            TreeDataGrid grid, HierarchicalTreeDataGridSource<TModel> source)
            where TModel : class
        {
            ArgumentNullException.ThrowIfNull(grid);
            ArgumentNullException.ThrowIfNull(source);

            // ToggleButton は押下でキャプチャして 1 段だけトグルするので、それより先(トンネル段)で
            // 拾って Handled にし、部分木ごとの開閉に差し替える。
            EventHandler<PointerPressedEventArgs> handler = (_, e) => OnPointerPressed(grid, source, e);
            grid.AddHandler(InputElement.PointerPressedEvent, handler, RoutingStrategies.Tunnel);
            return new Detach(() => grid.RemoveHandler(InputElement.PointerPressedEvent, handler));
        }

        private static void OnPointerPressed<TModel>(
            TreeDataGrid grid, HierarchicalTreeDataGridSource<TModel> source, PointerPressedEventArgs e)
            where TModel : class
        {
            if (e.Handled
                || !e.KeyModifiers.HasFlag(KeyModifiers.Shift)
                || !e.GetCurrentPoint(grid).Properties.IsLeftButtonPressed
                || e.Source is not Visual visual)
            {
                return;
            }
            // 対象は行のエクスパンダ(シェブロン)だけ。セルの中身に置かれた ToggleButton
            // (可視トグルの目アイコン等)は TemplatedParent で弾く。
            if (visual.FindAncestorOfType<ToggleButton>(includeSelf: true)
                is not { TemplatedParent: TreeDataGridExpanderCell })
            {
                return;
            }
            if (visual.FindAncestorOfType<TreeDataGridRow>() is not { RowIndex: >= 0 } row
                || row.RowIndex >= source.Rows.Count
                || source.Rows[row.RowIndex] is not HierarchicalRow<TModel> hierarchical)
            {
                return;
            }
            // 既定のトグル(1 段だけ)と行選択の変化を止める。
            e.Handled = true;
            bool expand = !hierarchical.IsExpanded;
            source.ExpandCollapseRecursive(hierarchical, _ => expand);
        }

        private sealed class Detach : IDisposable
        {
            private Action? _detach;

            public Detach(Action detach) => _detach = detach;

            public void Dispose()
            {
                _detach?.Invoke();
                _detach = null;
            }
        }
    }
}
