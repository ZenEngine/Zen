using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Input.Platform;
using Avalonia.Interactivity;
using Avalonia.LogicalTree;
using Avalonia.Markup.Xaml;
using Avalonia.VisualTree;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.UI;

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

        // ===== Add Component(パネル上部のボタン)=====

        /// <summary>
        /// 「+ コンポーネントを追加」でボタン直下に SearchPalette(検索付き候補・単発実行)を出す。
        /// 候補は開くたびに VM から取り直す(既に付いている型は VM 側で除外済み = 1 エンティティ 1 型)。
        /// 選択 → VM の AddComponentCommand → パレットが閉じる。
        /// </summary>
        private void OnAddComponentClick(object? sender, RoutedEventArgs e)
        {
            if (sender is not Control button || DataContext is not DetailPanelViewModel vm)
            {
                return;
            }
            // コンテンツブラウザの右クリックと同じ階層メニュー(AddComponentMenu のパス = サブメニュー)。
            // 候補は VM(文脈 Source)から、木の展開と検索欄はメニュー基盤(MenuIds.DetailPanelAddComponentMenu)が担う。
            IMenuService? menus = EditorUI.Menus;
            if (menus == null)
            {
                return;
            }
            IReadOnlyList<MenuNode> nodes = menus.Build(
                MenuIds.DetailPanelAddComponentMenu, new CommandContext { Source = vm });
            if (nodes.Count == 0)
            {
                return;
            }
            // 検索行は ItemsSource(ObservableCollection)を丸ごと入れ替えて絞り込むので、コピーせずそのまま渡す。
            var flyout = new MenuFlyout
            {
                Placement = PlacementMode.BottomEdgeAlignedLeft,
                ItemsSource = AvaloniaMenuFactory.BuildItemsWithSearch(nodes),
            };
            flyout.ShowAt(button);
        }

        /// <summary>
        /// コンポーネント見出しの ⋮: この行の右クリックメニューをボタンの下に開く(メニューの中身は XAML の 1 か所)。
        /// </summary>
        private void OnComponentMenuClick(object? sender, RoutedEventArgs e)
        {
            if (sender is not Control button)
            {
                return;
            }
            // 行全体(右クリック対象)の Panel = ContextMenu を持つ最寄りの祖先。
            Control? host = button;
            while (host != null && host.ContextMenu == null)
            {
                host = host.GetVisualParent() as Control;
            }
            if (host?.ContextMenu is not { } menu)
            {
                return;
            }
            // 右クリック(ポインタ位置に出す)の設定は閉じたら戻す(⋮ の配置を残すと次の右クリックもボタンの下に出る)。
            PlacementMode placement = menu.Placement;
            Control? target = menu.PlacementTarget;
            void Restore(object? _, RoutedEventArgs __)
            {
                menu.Closed -= Restore;
                menu.Placement = placement;
                menu.PlacementTarget = target;
            }
            menu.Closed += Restore;
            menu.Placement = PlacementMode.BottomEdgeAlignedRight;
            menu.PlacementTarget = button; // 出す位置 = ⋮ の下(開くのはメニューを持つ行 = 右クリックと同じメニュー)
            menu.Open(host);
            e.Handled = true;
        }

        private void OnAddClick(object? sender, RoutedEventArgs e) => RowOf(sender)?.AddAction?.Invoke();

        private void OnClearClick(object? sender, RoutedEventArgs e) => RowOf(sender)?.ClearAction?.Invoke();

        // 要素行の Insert/Duplicate/Delete はビルダ生成のメニューボタン(RowMenu)側で処理する。

        private void OnResetClick(object? sender, RoutedEventArgs e) => RowOf(sender)?.ResetAction?.Invoke();

        // ===== 名前/値 列幅の適用(行 Grid ⇔ DetailRow.NameWidth/ValueWidth)=====
        // ColumnDefinition は論理ツリー外で Binding の DataContext 追従が保証されないため、
        // Grid の DataContext(DetailRow)を見てコードで幅を設定し、行の幅変更(スプリッタ)に購読で追従する。
        // 購読先の行は Grid.Tag に控え、DataContext 差し替え/Unloaded で必ず外す(リーク/二重購読防止)。

        private void OnColumnsGridLoaded(object? sender, RoutedEventArgs e) => BindColumns(sender as Grid);

        private void OnColumnsGridDataContextChanged(object? sender, System.EventArgs e) => BindColumns(sender as Grid);

        private void OnColumnsGridUnloaded(object? sender, RoutedEventArgs e) => UnbindColumns(sender as Grid);

        private void BindColumns(Grid? grid)
        {
            if (grid == null)
            {
                return;
            }
            UnbindColumns(grid);
            if (grid.DataContext is not DetailRow row)
            {
                return;
            }
            grid.Tag = row;
            row.PropertyChanged += OnRowWidthChanged;
            ApplyColumns(grid, row);
            void OnRowWidthChanged(object? _, System.ComponentModel.PropertyChangedEventArgs args)
            {
                if (args.PropertyName is nameof(DetailRow.NameWidth) or nameof(DetailRow.ValueWidth))
                {
                    ApplyColumns(grid, row);
                }
            }
            _columnSubscriptions[grid] = OnRowWidthChanged;
        }

        private void UnbindColumns(Grid? grid)
        {
            if (grid == null || grid.Tag is not DetailRow previous)
            {
                return;
            }
            if (_columnSubscriptions.Remove(grid, out System.ComponentModel.PropertyChangedEventHandler? handler))
            {
                previous.PropertyChanged -= handler;
            }
            grid.Tag = null;
        }

        private static void ApplyColumns(Grid grid, DetailRow row)
        {
            if (grid.ColumnDefinitions.Count < 2)
            {
                return;
            }
            grid.ColumnDefinitions[0].Width = row.NameWidth;
            grid.ColumnDefinitions[1].Width = row.ValueWidth;
        }

        private readonly Dictionary<Grid, System.ComponentModel.PropertyChangedEventHandler> _columnSubscriptions = new();

        // 右クリックメニュー(展開/折りたたみ・コピー/ペースト)は XAML から VM の RelayCommand へ直接バインド。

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
