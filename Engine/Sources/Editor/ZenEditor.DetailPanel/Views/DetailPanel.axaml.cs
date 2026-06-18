using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Input.Platform;
using Avalonia.Interactivity;
using Avalonia.LogicalTree;
using Avalonia.Markup.Xaml;
using Avalonia.VisualTree;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection;

namespace ZenEditor.DetailPanel.Views
{
    public partial class DetailPanel : UserControl
    {
        private const string DragFormat = "zen.detailrow";

        // D&D 中に挿入ラインを出している行(切り替え時にクリアする)。
        private DetailRow? _indicated;

        public DetailPanel()
        {
            InitializeComponent();

            if (this.FindControl<ListBox>("RowList") is { } list)
            {
                list.AddHandler(DragDrop.DragOverEvent, OnDragOver);
                list.AddHandler(DragDrop.DropEvent, OnDrop);
                list.AddHandler(DragDrop.DragLeaveEvent, (_, _) => ClearIndicator());
            }
        }

        private static DetailRow? RowOf(object? sender) => (sender as Control)?.DataContext as DetailRow;

        // ===== 名前/値 列スプリッタ =====

        private bool _draggingSplitter;

        private void OnSplitterPressed(object? sender, PointerPressedEventArgs e)
        {
            _draggingSplitter = true;
            e.Pointer.Capture(sender as IInputElement);
            e.Handled = true;
        }

        private void OnSplitterMoved(object? sender, PointerEventArgs e)
        {
            if (!_draggingSplitter ||
                this.FindControl<Grid>("ColumnOverlay") is not { } overlay ||
                DataContext is not ViewModels.DetailPanelViewModel vm)
            {
                return;
            }
            double track = overlay.Bounds.Width - 22.0; // Reset 列ぶんを除く
            if (track <= 0)
            {
                return;
            }
            double x = e.GetPosition(overlay).X;
            vm.SetNameFraction(x / track);
        }

        private void OnSplitterReleased(object? sender, PointerReleasedEventArgs e)
        {
            _draggingSplitter = false;
            e.Pointer.Capture(null);
        }

        private void OnAddClick(object? sender, RoutedEventArgs e) => RowOf(sender)?.AddAction?.Invoke();

        private void OnClearClick(object? sender, RoutedEventArgs e) => RowOf(sender)?.ClearAction?.Invoke();

        // 要素行の Insert/Duplicate/Delete はビルダ生成のメニューボタン(RowMenu)側で処理する。

        private void OnResetClick(object? sender, RoutedEventArgs e) => RowOf(sender)?.ResetAction?.Invoke();

        // ===== 右クリック コンテキストメニュー =====

        private DetailPanelViewModel? Vm => DataContext as DetailPanelViewModel;

        private IClipboard? Clipboard => TopLevel.GetTopLevel(this)?.Clipboard;

        // メニュー項目の DataContext(= 行)。継承されない場合は ContextMenu の対象から辿る。
        private static DetailRow? MenuRow(object? sender)
        {
            if (sender is not Control c)
            {
                return null;
            }
            if (c.DataContext is DetailRow r)
            {
                return r;
            }
            if (c.FindLogicalAncestorOfType<ContextMenu>() is { PlacementTarget: Control target } &&
                target.DataContext is DetailRow r2)
            {
                return r2;
            }
            return null;
        }

        private void OnExpandAllClick(object? sender, RoutedEventArgs e)
        {
            if (MenuRow(sender) is { } row)
            {
                Vm?.ExpandSubtree(row, true);
            }
        }

        private void OnCollapseAllClick(object? sender, RoutedEventArgs e)
        {
            if (MenuRow(sender) is { } row)
            {
                Vm?.ExpandSubtree(row, false);
            }
        }

        private async void OnCopyValueClick(object? sender, RoutedEventArgs e)
        {
            if (MenuRow(sender)?.Handle is { } h && h.Get() is { } value && Clipboard is { } clip)
            {
                await clip.SetTextAsync(PropertyValueJson.Export(value));
            }
        }

        private async void OnPasteValueClick(object? sender, RoutedEventArgs e)
        {
            if (MenuRow(sender)?.Handle is { } h && Clipboard is { } clip)
            {
                string? text = await clip.GetTextAsync();
                if (text != null && PropertyValueJson.Import(text, h.Desc.Type, h.Registry) is { } value)
                {
                    h.Set(value);
                    Vm?.Refresh();
                }
            }
        }

        private async void OnCopyNameClick(object? sender, RoutedEventArgs e)
        {
            if (MenuRow(sender) is { } r && Clipboard is { } clip)
            {
                await clip.SetTextAsync(r.Header);
            }
        }

        // ===== 配列要素のドラッグ&ドロップ並べ替え =====

        private async void OnDragHandlePressed(object? sender, PointerPressedEventArgs e)
        {
            if (RowOf(sender) is { IsArrayElement: true } row)
            {
                var data = new DataObject();
                data.Set(DragFormat, row);
                e.Handled = true;
                await DragDrop.DoDragDrop(e, data, DragDropEffects.Move);
                ClearIndicator();
            }
        }

        private void OnDragOver(object? sender, DragEventArgs e)
        {
            if (ResolveDrop(e, out _, out DetailRow? tgt, out bool below) && tgt != null)
            {
                Indicate(tgt, below ? DropPos.Below : DropPos.Above);
                e.DragEffects = DragDropEffects.Move;
            }
            else
            {
                ClearIndicator();
                e.DragEffects = DragDropEffects.None;
            }
            e.Handled = true;
        }

        private void OnDrop(object? sender, DragEventArgs e)
        {
            if (ResolveDrop(e, out DetailRow? src, out DetailRow? tgt, out bool below) && src != null && tgt != null)
            {
                int gap = tgt.ElementIndex + (below ? 1 : 0);
                src.MoveElement?.Invoke(src.ElementIndex, gap);
            }
            ClearIndicator();
            e.Handled = true;
        }

        /// <summary>ドロップ先の妥当性 + ターゲット要素行 + 上半分/下半分を判定する。</summary>
        private static bool ResolveDrop(DragEventArgs e, out DetailRow? src, out DetailRow? tgt, out bool below)
        {
            src = e.Data.Get(DragFormat) as DetailRow;
            below = false;
            tgt = null;

            // ターゲットの ListBoxItem を辿る。
            Visual? v = e.Source as Visual;
            while (v != null && v is not ListBoxItem)
            {
                v = v.GetVisualParent();
            }
            if (v is not ListBoxItem item || item.DataContext is not DetailRow row)
            {
                return false;
            }
            tgt = row;

            if (src is not { IsArrayElement: true } || tgt is not { IsArrayElement: true } ||
                ReferenceEquals(src, tgt) || src.ArrayKey != tgt.ArrayKey)
            {
                return false;
            }

            below = e.GetPosition(item).Y > item.Bounds.Height / 2.0;
            return true;
        }

        private void Indicate(DetailRow row, DropPos pos)
        {
            if (!ReferenceEquals(_indicated, row))
            {
                ClearIndicator();
                _indicated = row;
            }
            row.DropIndicator = pos;
        }

        private void ClearIndicator()
        {
            if (_indicated != null)
            {
                _indicated.DropIndicator = DropPos.None;
                _indicated = null;
            }
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
