using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using ZenEditor.AssetTools.Controls;
using ZenEditor.Controls.Timeline;
using ZenEditor.Controls.Tracks;
using ZenEditor.SequenceEditor.ViewModels;

namespace ZenEditor.SequenceEditor.Views
{
    /// <summary>
    /// Sequence エディタのビュー。ロジックは <see cref="SequenceEditorViewModel"/>。ここは XAML バインドで済まない結線だけ:
    /// 行見出しの右クリック / +(VM の RowMenuItem → ContextMenu)、ダブルクリックのリネーム、ドラッグ並べ替え、
    /// ルーラの再生範囲ドラッグ、Spawnable / クリップのピッカーのサービス注入、展開状態の記憶。
    /// </summary>
    public partial class SequenceEditorView : UserControl
    {
        public SequenceEditorView()
        {
            InitializeComponent();
            DataContextChanged += (_, _) => WireViewModel();
            if (this.FindControl<TrackHeaderView>("Header") is { } header)
            {
                header.RowContextRequested += OnRowContextRequested;
                header.RowAddRequested += OnRowContextRequested; // 「+」= 同じ追加メニュー
                header.RowActivated += OnRowActivated;
                header.RowMoveRequested += (_, e) => ViewModel?.MoveRow(e.Row, e.NewIndex);
            }
            if (this.FindControl<TimeRuler>("Ruler") is { } ruler)
            {
                ruler.ContentRangeChanged += (_, _) => ViewModel?.OnPlaybackRangeEdited();
            }
            if (this.FindControl<AssetPickerButton>("SpawnablePicker") is { } spawnable)
            {
                spawnable.Content = "+ Spawnable";
                spawnable.PropertyChanged += (_, e) =>
                {
                    if (e.Property != AssetPickerButton.SelectedIdProperty || !spawnable.SelectedId.IsValid) { return; }
                    ViewModel?.AddSpawnable(spawnable.SelectedId);
                    spawnable.SelectedId = default; // ピッカーは「追加」ボタン扱い(値を保持しない)
                };
            }
        }

        private SequenceEditorViewModel? ViewModel => DataContext as SequenceEditorViewModel;

        private void WireViewModel()
        {
            SequenceEditorViewModel? vm = ViewModel;
            if (vm == null) { return; }
            if (this.FindControl<AssetPickerButton>("SpawnablePicker") is { } spawnable)
            {
                spawnable.Registry = vm.Registry;
                spawnable.Types = vm.Types;
                spawnable.Thumbnails = vm.Thumbnails;
                spawnable.Filter = SequenceEditorViewModel.IsPrefab;
            }
            if (this.FindControl<AssetPickerButton>("ClipPicker") is { } clip)
            {
                clip.Registry = vm.Registry;
                clip.Types = vm.Types;
                clip.Thumbnails = vm.Thumbnails;
                clip.Filter = SequenceEditorViewModel.IsAnimClip;
            }
            if (vm.Document != null)
            {
                vm.Document.Tracks.RowsChanged += () => vm.Document?.RememberExpansion();
            }
        }

        private void OnRowContextRequested(object? sender, TrackRowEventArgs e)
        {
            SequenceEditorViewModel? vm = ViewModel;
            if (vm == null || sender is not Control anchor) { return; }
            IReadOnlyList<RowMenuItem> items = vm.BuildRowMenu(e.Row);
            if (items.Count == 0) { return; }
            var menu = new ContextMenu { ItemsSource = ToMenuItems(items), Placement = PlacementMode.Pointer };
            menu.Open(anchor);
        }

        /// <summary>ダブルクリック: バインディング行はその場でリネーム(フライアウトの TextBox)、それ以外は展開の切り替え。</summary>
        private void OnRowActivated(object? sender, TrackRowEventArgs e)
        {
            SequenceEditorViewModel? vm = ViewModel;
            if (vm == null || sender is not TrackHeaderView header) { return; }
            if (e.Row.Tag is not Document.BindingRowTag)
            {
                vm.Document?.Tracks.ToggleExpanded(e.Row);
                return;
            }
            var box = new TextBox { Text = e.Row.Name, MinWidth = 160, Watermark = "Binding name" };
            var flyout = new Flyout { Content = box, Placement = PlacementMode.Pointer, ShowMode = FlyoutShowMode.Transient };
            box.KeyDown += (_, k) =>
            {
                if (k.Key == Key.Enter)
                {
                    vm.RenameBinding(e.Row, box.Text ?? string.Empty);
                    flyout.Hide();
                    k.Handled = true;
                }
                else if (k.Key == Key.Escape)
                {
                    flyout.Hide();
                    k.Handled = true;
                }
            };
            flyout.ShowAt(header);
            box.Focus();
            box.SelectAll();
        }

        private static List<object> ToMenuItems(IReadOnlyList<RowMenuItem> items)
        {
            var list = new List<object>();
            foreach (RowMenuItem item in items)
            {
                if (item.IsSeparator) { list.Add(new Separator()); continue; }
                var mi = new MenuItem { Header = item.Header };
                if (item.Children.Count > 0)
                {
                    mi.ItemsSource = ToMenuItems(item.Children);
                }
                else if (item.Action != null)
                {
                    System.Action action = item.Action;
                    mi.Click += (_, _) => action();
                }
                else
                {
                    mi.IsEnabled = false; // 見出し(理由の表示など)
                }
                list.Add(mi);
            }
            return list;
        }
    }
}
