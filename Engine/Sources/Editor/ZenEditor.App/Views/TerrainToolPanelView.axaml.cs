using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Markup.Xaml;
using Avalonia.VisualTree;
using ZenEditor.App.ViewModels;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// Terrain パネル。バインドは XAML 側。ここはジェスチャ → VM の橋渡しだけ:
    /// 名前のその場編集の確定/取消(イベント配線)・右クリックで行を選ぶ・行のドラッグで並べ替え(挿入位置の線)。
    /// </summary>
    public partial class TerrainToolPanelView : UserControl
    {
        /** ドラッグとみなす移動量(px)。これ未満はクリック(行の選択・目/錠)。 */
        private const double DragThreshold = 4.0;

        private ItemsControl? _layerList;
        private Border? _dropIndicator;
        private TerrainLayerRowViewModel? _pressedRow;
        private Point _pressedAt;
        private bool _dragging;
        private int _dropGap = -1;

        public TerrainToolPanelView()
        {
            InitializeComponent();
            _layerList = this.FindControl<ItemsControl>("LayerList");
            _dropIndicator = this.FindControl<Border>("DropIndicator");
            if (_layerList != null)
            {
                // 行のボタン(名前・目・錠)が押下を処理済みにしても見えるよう、トンネル + handledEventsToo で拾う。
                _layerList.AddHandler(PointerPressedEvent, OnLayerPointerPressed, RoutingStrategies.Tunnel, handledEventsToo: true);
                _layerList.AddHandler(PointerMovedEvent, OnLayerPointerMoved, RoutingStrategies.Tunnel, handledEventsToo: true);
                _layerList.AddHandler(PointerReleasedEvent, OnLayerPointerReleased, RoutingStrategies.Tunnel, handledEventsToo: true);
                _layerList.AddHandler(PointerCaptureLostEvent, (_, _) => EndDrag(), RoutingStrategies.Bubble, handledEventsToo: true);
                _layerList.AddHandler(KeyDownEvent, OnLayerKeyDown, RoutingStrategies.Tunnel, handledEventsToo: true);
            }
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }

        // パネルが画面に出た / 外れた(ドックのタブの切り替えで中身が付け外しされる)を VM へ知らせる。
        // 外れるときには DataContext が既に外れていることがあるので、知らせる相手は覚えておく。
        private TerrainToolPanelViewModel? _shownTo;

        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            NotifyShown(DataContext as TerrainToolPanelViewModel);
        }

        protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnDetachedFromVisualTree(e);
            NotifyShown(null);
        }

        protected override void OnDataContextChanged(EventArgs e)
        {
            base.OnDataContextChanged(e);
            NotifyShown(this.GetVisualRoot() != null ? DataContext as TerrainToolPanelViewModel : null);
        }

        private void NotifyShown(TerrainToolPanelViewModel? vm)
        {
            if (ReferenceEquals(vm, _shownTo))
            {
                return;
            }
            _shownTo?.SetPanelShown(false);
            _shownTo = vm;
            vm?.SetPanelShown(true);
        }

        private void OnLayerRenameCommitted(object? sender, RoutedEventArgs e) =>
            ((sender as Control)?.DataContext as TerrainLayerRowViewModel)?.CommitRename();

        private void OnLayerRenameCancelled(object? sender, RoutedEventArgs e) =>
            ((sender as Control)?.DataContext as TerrainLayerRowViewModel)?.CancelRename();

        private static TerrainLayerRowViewModel? RowAt(object? source)
        {
            for (Visual? v = source as Visual; v != null; v = v.GetVisualParent())
            {
                if (v is Control { DataContext: TerrainLayerRowViewModel row })
                {
                    return row;
                }
            }
            return null;
        }

        private void OnLayerPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            TerrainLayerRowViewModel? row = RowAt(e.Source);
            if (row == null || row.IsEditing || _layerList == null)
            {
                return;
            }
            PointerPointProperties props = e.GetCurrentPoint(_layerList).Properties;
            if (props.IsRightButtonPressed)
            {
                // アウトライナーと同じ: 右クリックした行を選んでからメニュー(メニューの対象 = その行)。
                if (row.Selectable && !row.IsTarget)
                {
                    row.SelectCommand.Execute(null);
                }
                return;
            }
            if (props.IsLeftButtonPressed)
            {
                _pressedRow = row;
                _pressedAt = e.GetPosition(_layerList);
            }
        }

        private void OnLayerPointerMoved(object? sender, PointerEventArgs e)
        {
            if (_pressedRow == null || _layerList == null)
            {
                return;
            }
            Point p = e.GetPosition(_layerList);
            if (!_dragging)
            {
                if (Math.Abs(p.Y - _pressedAt.Y) < DragThreshold && Math.Abs(p.X - _pressedAt.X) < DragThreshold)
                {
                    return;
                }
                _dragging = true;
                e.Pointer.Capture(_layerList); // 押下中のボタンから奪う = 離してもクリック扱いにしない
            }
            UpdateDropIndicator(p.Y);
            e.Handled = true;
        }

        private void OnLayerPointerReleased(object? sender, PointerReleasedEventArgs e)
        {
            if (_dragging && _pressedRow != null && _dropGap >= 0 && DataContext is TerrainToolPanelViewModel vm)
            {
                vm.MoveLayerToGap(_pressedRow, _dropGap);
                e.Handled = true;
            }
            bool wasDragging = _dragging;
            EndDrag();
            if (wasDragging)
            {
                e.Pointer.Capture(null);
            }
        }

        private void OnLayerKeyDown(object? sender, KeyEventArgs e)
        {
            if (_dragging && e.Key == Key.Escape)
            {
                EndDrag(); // 取り消し(並べ替えない)
                e.Handled = true;
            }
        }

        private void EndDrag()
        {
            _dragging = false;
            _pressedRow = null;
            _dropGap = -1;
            if (_dropIndicator != null)
            {
                _dropIndicator.IsVisible = false;
            }
        }

        /** ポインタの Y から挿入すき間(0 = 先頭の行の上 … 行数 = 最後の行の下)を求め、線をそこへ置く。 */
        private void UpdateDropIndicator(double y)
        {
            if (_layerList == null || _dropIndicator == null)
            {
                return;
            }
            int count = _layerList.ItemCount;
            int gap = count;
            double lineY = 0.0;
            for (int i = 0; i < count; i++)
            {
                if (_layerList.ContainerFromIndex(i) is not Control container
                    || container.TranslatePoint(new Point(0, 0), _layerList) is not Point top)
                {
                    continue;
                }
                double height = container.Bounds.Height;
                if (y < top.Y + height * 0.5)
                {
                    gap = i;
                    lineY = top.Y;
                    break;
                }
                lineY = top.Y + height;
            }
            _dropGap = gap;
            _dropIndicator.Width = _layerList.Bounds.Width;
            Canvas.SetLeft(_dropIndicator, 0);
            Canvas.SetTop(_dropIndicator, Math.Max(0.0, lineY - 1.0));
            _dropIndicator.IsVisible = true;
        }
    }
}
