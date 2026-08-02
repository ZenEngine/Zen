using System.Linq;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Markup.Xaml;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Extensibility;
using ZenEditor.UI;

namespace ZenEditor.ContentBrowser.Views
{
    public partial class ContentBrowser : UserControl
    {
        public ContentBrowser()
        {
            InitializeComponent();
        }

        /// <summary>
        /// 型フィルタ popup を開く直前に選択肢をレジストリと同期し、内容(チェック可能 SearchPalette)を
        /// 組み直す。型登録は VM 構築より後(Contribute 時)なので、開くたびに取り直さないと一覧が
        /// 空のままになる。チェック状態は VM の <see cref="AssetTypeFilterOption.IsSelected"/> と
        /// 双方向(表示=Get / トグル=Set、Clear 後はパレットが再読込)。
        /// </summary>
        private void OnFilterFlyoutOpening(object? sender, System.EventArgs e)
        {
            if (DataContext is not ContentBrowserViewModel vm || sender is not Flyout flyout)
            {
                return;
            }
            vm.AssetViewModel.RefreshTypeFilters();

            var items = vm.AssetViewModel.TypeFilters
                .Select(f => new SearchPaletteItem
                {
                    DisplayName = f.Name,
                    GetIsChecked = () => f.IsSelected,
                    SetIsChecked = v => f.IsSelected = v,
                })
                .ToList();
            var palette = new SearchPalette(items, new SearchPaletteOptions
            {
                // 型が増えて 20 超になったときだけ検索欄が出る(メニュー検索と同じ閾値)。
                SearchThreshold = MenuSearch.DefaultThreshold,
                FooterActions = new[]
                {
                    new SearchPaletteAction
                    {
                        Label = "Clear",
                        Execute = () => vm.AssetViewModel.ClearTypeFilterCommand.Execute(null),
                    },
                },
            });
            palette.CloseRequested += flyout.Hide;
            flyout.Content = new StackPanel
            {
                Spacing = 2,
                Children =
                {
                    new TextBlock
                    {
                        Text = "Asset Type",
                        FontWeight = Avalonia.Media.FontWeight.SemiBold,
                        Margin = new Avalonia.Thickness(4, 4, 4, 0),
                    },
                    palette,
                },
            };
        }

        /// <summary>マウスの戻る/進むボタンで履歴ナビゲーションする。</summary>
        private void OnPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            if (DataContext is not ContentBrowserViewModel vm)
            {
                return;
            }

            PointerUpdateKind kind = e.GetCurrentPoint(this).Properties.PointerUpdateKind;
            if (kind == PointerUpdateKind.XButton1Pressed)
            {
                if (vm.GoBackCommand.CanExecute(null))
                {
                    vm.GoBackCommand.Execute(null);
                }
                e.Handled = true;
            }
            else if (kind == PointerUpdateKind.XButton2Pressed)
            {
                if (vm.GoForwardCommand.CanExecute(null))
                {
                    vm.GoForwardCommand.Execute(null);
                }
                e.Handled = true;
            }
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
