using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Controls.Primitives.PopupPositioning;
using Avalonia.Input;
using Avalonia.VisualTree;
using ZenEditor.UiLayoutEditor.Model;
using ZenEditor.UiLayoutEditor.ViewModels;

namespace ZenEditor.UiLayoutEditor.Views
{
    /// <summary>
    /// パレット / 階層 / 詳細。View はポインタ位置を「どの行の前・中・後」へ翻訳して VM に渡すだけで、
    /// 置けるかどうかの判定とコミットは VM → <see cref="UiLayoutDocument"/>(ネイティブのウィジェット作法)が行う。
    /// </summary>
    public partial class UiLayoutEditorView : UserControl
    {
        /// <summary>パレット → 階層のドラッグで運ぶ型名のフォーマット。</summary>
        public const string WidgetTypeFormat = "ZenEditor.UiLayout.WidgetType";

        private const double DragThreshold = 4;

        private IReadOnlyList<UiWidgetNode> _draggedNodes = new List<UiWidgetNode>();
        private UiPaletteItem? _pressedPaletteItem;
        private Point _pressedAt;

        public UiLayoutEditorView()
        {
            InitializeComponent();

            // パレット: 押して動かしたらドラッグ開始(クリック/ダブルクリックを壊さない)、ダブルクリックで追加。
            Palette.AddHandler(PointerPressedEvent, OnPalettePointerPressed, handledEventsToo: true);
            Palette.AddHandler(PointerMovedEvent, OnPalettePointerMoved, handledEventsToo: true);
            Palette.AddHandler(PointerReleasedEvent, (_, _) => _pressedPaletteItem = null, handledEventsToo: true);
            Palette.AddHandler(Gestures.DoubleTappedEvent, OnPaletteDoubleTapped);

            // パレットからのドロップ。TreeDataGrid 自身の DragOver は行ドラッグ以外を None にするが Handled は立てない
            // (SceneOutliner と同じ事情)ので、UserControl 層(バブル後段)で受理し直す。
            AddHandler(DragDrop.DragOverEvent, OnPaletteDragOver);
            AddHandler(DragDrop.DropEvent, OnPaletteDrop);
            AddHandler(DragDrop.DragLeaveEvent, (_, _) => HideDropMarker());
        }

        /// <summary>
        /// プレビューで右クリックした位置にウィジェットのメニューを開く(x/y = プレビュー窓のクライアント物理 px)。
        /// ランタイムの窓の上は Avalonia に入力が来ないので、ランタイムが位置を返し、ここで開く(メニューは別窓 = airspace を越える)。
        /// </summary>
        public void OpenPreviewContextMenu(double physicalX, double physicalY)
        {
            if (PreviewHost.ContextMenu is not { } menu)
            {
                return;
            }
            double scaling = TopLevel.GetTopLevel(this)?.RenderScaling ?? 1.0;
            menu.Placement = PlacementMode.AnchorAndGravity;
            menu.PlacementAnchor = PopupAnchor.TopLeft;
            menu.PlacementGravity = PopupGravity.BottomRight;
            menu.PlacementRect = new Rect(physicalX / scaling, physicalY / scaling, 1, 1);
            menu.Open(PreviewHost);
        }

        private UiLayoutEditorViewModel? Vm => DataContext as UiLayoutEditorViewModel;

        /// <summary>ランタイムのプレビュー窓を埋め込む枠(プレビューセッションが使う)。</summary>
        public ZenEditor.UI.ExternalHwndHost? PreviewViewportHost => PreviewHost;

        /// <summary>プレビュー枠の文字(null = 消す。ランタイムが映っている間は消す)。</summary>
        public void SetPreviewPlaceholder(string? text)
        {
            PreviewPlaceholder.IsVisible = text != null;
            PreviewPlaceholder.Text = text ?? string.Empty;
        }

        // ===== パレット =====

        private static UiPaletteItem? PaletteItemAt(object? source) =>
            (source as Visual)?.FindAncestorOfType<Border>(includeSelf: true) is { } border && border.Classes.Contains("paletteItem")
                ? border.DataContext as UiPaletteItem
                : null;

        private void OnPalettePointerPressed(object? sender, PointerPressedEventArgs e)
        {
            _pressedPaletteItem = e.GetCurrentPoint(this).Properties.IsLeftButtonPressed ? PaletteItemAt(e.Source) : null;
            _pressedAt = e.GetPosition(this);
        }

        private async void OnPalettePointerMoved(object? sender, PointerEventArgs e)
        {
            if (_pressedPaletteItem is not { } item)
            {
                return;
            }
            Point now = e.GetPosition(this);
            if (System.Math.Abs(now.X - _pressedAt.X) < DragThreshold && System.Math.Abs(now.Y - _pressedAt.Y) < DragThreshold)
            {
                return;
            }
            _pressedPaletteItem = null;
            var data = new DataObject();
            data.Set(WidgetTypeFormat, item.TypeName);
            await DragDrop.DoDragDrop(e, data, DragDropEffects.Copy);
            HideDropMarker();
        }

        private void OnPaletteDoubleTapped(object? sender, TappedEventArgs e)
        {
            if (PaletteItemAt(e.Source) is { } item)
            {
                Vm?.AddFromPalette(item.TypeName);
            }
        }

        // ===== パレット → 階層 =====

        /// <summary>ドロップ先 = ポインタ下の行と、その行の中での位置。行が無い場所はルートの子。</summary>
        private (UiWidgetNode Target, UiDropPosition Position, TreeDataGridRow? Row)? ResolvePaletteDrop(
            DragEventArgs e, string typeName)
        {
            if (Vm is not { } vm || vm.Roots.Count == 0)
            {
                return null;
            }
            if ((e.Source as Visual)?.FindAncestorOfType<TreeDataGridRow>(includeSelf: true) is not { Model: UiWidgetNode node } row)
            {
                return (e.Source as Visual)?.FindAncestorOfType<TreeDataGrid>(includeSelf: true) == Hierarchy
                    ? (vm.Roots[0], UiDropPosition.Inside, null)
                    : null;
            }
            double y = e.GetPosition(row).Y;
            double h = System.Math.Max(1, row.Bounds.Height);
            // 上 1/4 = 前、下 1/4 = 後、中央 = 子として。子を持てない行は上下半分で前/後。
            UiDropPosition position = y < h * 0.25 ? UiDropPosition.Before : y > h * 0.75 ? UiDropPosition.After : UiDropPosition.Inside;
            if (position == UiDropPosition.Inside && !vm.CanDropNew(typeName, node, UiDropPosition.Inside))
            {
                position = y < h * 0.5 ? UiDropPosition.Before : UiDropPosition.After;
            }
            else if (position != UiDropPosition.Inside && !vm.CanDropNew(typeName, node, position)
                && vm.CanDropNew(typeName, node, UiDropPosition.Inside))
            {
                position = UiDropPosition.Inside; // ルート行の前後など
            }
            return (node, position, row);
        }

        private void OnPaletteDragOver(object? sender, DragEventArgs e)
        {
            if (e.Data.Get(WidgetTypeFormat) is not string typeName)
            {
                return; // 行ドラッグ等は TreeDataGrid 既定の処理に任せる
            }
            e.Handled = true;
            if (ResolvePaletteDrop(e, typeName) is { } drop && Vm!.CanDropNew(typeName, drop.Target, drop.Position))
            {
                e.DragEffects = DragDropEffects.Copy;
                ShowDropMarker(drop.Row, drop.Position);
            }
            else
            {
                e.DragEffects = DragDropEffects.None;
                HideDropMarker();
            }
        }

        private void OnPaletteDrop(object? sender, DragEventArgs e)
        {
            if (e.Data.Get(WidgetTypeFormat) is not string typeName)
            {
                return;
            }
            e.Handled = true;
            HideDropMarker();
            if (ResolvePaletteDrop(e, typeName) is { } drop)
            {
                Vm?.DropNew(typeName, drop.Target, drop.Position);
            }
        }

        private void ShowDropMarker(TreeDataGridRow? row, UiDropPosition position)
        {
            if (row == null || row.TranslatePoint(default, DropAdorner) is not { } origin)
            {
                // 行の無い場所 = ルートの子: 階層全体を枠で示す。
                Canvas.SetLeft(DropMarker, 0);
                Canvas.SetTop(DropMarker, 0);
                DropMarker.Width = DropAdorner.Bounds.Width;
                DropMarker.Height = DropAdorner.Bounds.Height;
                DropMarker.BorderThickness = new Thickness(2);
                DropMarker.IsVisible = true;
                return;
            }
            double width = row.Bounds.Width;
            double height = row.Bounds.Height;
            Canvas.SetLeft(DropMarker, origin.X);
            DropMarker.Width = width;
            switch (position)
            {
                case UiDropPosition.Inside:
                    Canvas.SetTop(DropMarker, origin.Y);
                    DropMarker.Height = height;
                    DropMarker.BorderThickness = new Thickness(2);
                    break;
                case UiDropPosition.Before:
                    Canvas.SetTop(DropMarker, origin.Y - 1);
                    DropMarker.Height = 2;
                    DropMarker.BorderThickness = new Thickness(0, 2, 0, 0);
                    break;
                default:
                    Canvas.SetTop(DropMarker, origin.Y + height - 1);
                    DropMarker.Height = 2;
                    DropMarker.BorderThickness = new Thickness(0, 2, 0, 0);
                    break;
            }
            DropMarker.IsVisible = true;
        }

        private void HideDropMarker() => DropMarker.IsVisible = false;

        // ===== 階層内の行ドラッグ(並べ替え・親の付け替え) =====

        private static UiDropPosition? ToDropPosition(TreeDataGridRowDropPosition position) => position switch
        {
            TreeDataGridRowDropPosition.Before => UiDropPosition.Before,
            TreeDataGridRowDropPosition.Inside => UiDropPosition.Inside,
            TreeDataGridRowDropPosition.After => UiDropPosition.After,
            _ => null,
        };

        private void OnRowDragStarted(object? sender, TreeDataGridRowDragStartedEventArgs e) =>
            _draggedNodes = e.Models.OfType<UiWidgetNode>().ToList();

        private void OnRowDragOver(object? sender, TreeDataGridRowDragEventArgs e)
        {
            if (Vm is not { } vm || _draggedNodes.Count != 1 || e.TargetRow?.Model is not UiWidgetNode target
                || ToDropPosition(e.Position) is not { } position || !vm.CanMoveTo(_draggedNodes[0], target, position))
            {
                e.Inner.DragEffects = DragDropEffects.None;
            }
        }

        private void OnRowDrop(object? sender, TreeDataGridRowDragEventArgs e)
        {
            e.Handled = true; // 既定の自動移動をさせない(コミットは Document 経由 = Undo に載る)
            if (Vm is { } vm && _draggedNodes.Count == 1 && e.TargetRow?.Model is UiWidgetNode target
                && ToDropPosition(e.Position) is { } position)
            {
                vm.MoveTo(_draggedNodes[0], target, position);
            }
            _draggedNodes = new List<UiWidgetNode>();
        }
    }
}
