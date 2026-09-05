using System.Collections.Specialized;
using System.ComponentModel;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Threading;
using Avalonia.VisualTree;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.UI;

namespace ZenEditor.ContentBrowser.Views
{
    public partial class ContentBrowser : UserControl
    {
        private ContentBrowserViewModel? _vm;
        private Button? _openChevron;     // 開いている › (ホバーで隣へ切り替えるため)
        private MenuFlyout? _openFlyout;

        public ContentBrowser()
        {
            InitializeComponent(); // 生成版(x:Name フィールドを持つ)。手書きの Load 版は使わない。
            DataContextChanged += (_, _) => AttachViewModel(DataContext as ContentBrowserViewModel);
            // 子要素のどこかがフォーカスを得たら、このペインを「アクティブ」として台帳へ通知する(バブルで拾う)。
            AddHandler(GotFocusEvent, (_, _) => _vm?.NotifyFocused(), RoutingStrategies.Bubble, handledEventsToo: true);
            Crumbs.PropertyChanged += (_, e) =>
            {
                if (e.Property == BreadcrumbPanel.HiddenCountProperty)
                {
                    _vm?.SetCollapsedBreadcrumbCount(Crumbs.HiddenCount);
                }
            };
        }

        private void AttachViewModel(ContentBrowserViewModel? vm)
        {
            if (_vm != null)
            {
                _vm.Breadcrumbs.CollectionChanged -= OnBreadcrumbsChanged;
                _vm.PropertyChanged -= OnViewModelPropertyChanged;
            }
            _vm = vm;
            if (_vm != null)
            {
                _vm.Breadcrumbs.CollectionChanged += OnBreadcrumbsChanged;
                _vm.PropertyChanged += OnViewModelPropertyChanged;
            }
            RebuildBreadcrumbs();
        }

        // ===== パンくず =====

        private void OnBreadcrumbsChanged(object? sender, NotifyCollectionChangedEventArgs e) => RebuildBreadcrumbs();

        /// <summary>Breadcrumbs から « ボタン + セグメント(ラベル + ›)を組み直す。畳む判断は BreadcrumbPanel。</summary>
        private void RebuildBreadcrumbs()
        {
            CloseOpenChevron();
            Crumbs.Children.Clear();
            if (_vm == null)
            {
                return;
            }

            var overflow = new Button { Content = "«", Classes = { "overflow" } };
            ToolTip.SetTip(overflow, "Collapsed folders");
            overflow.Click += OnOverflowClick;
            Crumbs.Children.Add(overflow);

            foreach (BreadcrumbSegment seg in _vm.Breadcrumbs)
            {
                var label = new Button
                {
                    Content = new TextBlock { Text = seg.Label, TextTrimming = TextTrimming.CharacterEllipsis },
                    Classes = { "crumb" },
                    Tag = seg,
                };
                ToolTip.SetTip(label, seg.Path);
                if (seg.IsCurrent)
                {
                    label.Classes.Add("current");
                }
                label.Click += (_, _) => _vm?.NavigateToPathCommand.Execute(seg.Path);

                var chevron = new Button
                {
                    Content = "›",
                    Classes = { "chevron" },
                    Tag = seg,
                    IsEnabled = seg.HasChildren,
                };
                chevron.Click += OnChevronClick;
                chevron.PointerEntered += OnChevronPointerEntered;

                Crumbs.Children.Add(new StackPanel
                {
                    Orientation = Avalonia.Layout.Orientation.Horizontal,
                    Children = { label, chevron },
                });
            }
        }

        private void OnOverflowClick(object? sender, RoutedEventArgs e)
        {
            if (_vm == null || sender is not Button button)
            {
                return;
            }
            var flyout = new MenuFlyout { Placement = PlacementMode.BottomEdgeAlignedLeft };
            foreach (BreadcrumbSegment seg in _vm.CollapsedBreadcrumbs)
            {
                flyout.Items.Add(MakeFolderItem(seg));
            }
            ShowChevronFlyout(button, flyout);
        }

        private void OnChevronClick(object? sender, RoutedEventArgs e)
        {
            if (sender is Button button && button.Tag is BreadcrumbSegment seg)
            {
                OpenChevron(button, seg);
            }
        }

        /// <summary>どこかの › が開いている間に別の › へホバーしたら、そちらへ切り替える(メニューバー挙動)。</summary>
        private void OnChevronPointerEntered(object? sender, PointerEventArgs e)
        {
            if (_openChevron != null && sender is Button button && button != _openChevron
                && button.IsEnabled && button.Tag is BreadcrumbSegment seg)
            {
                OpenChevron(button, seg);
            }
        }

        private void OpenChevron(Button button, BreadcrumbSegment seg)
        {
            if (_vm == null)
            {
                return;
            }
            var flyout = new MenuFlyout { Placement = PlacementMode.BottomEdgeAlignedLeft };
            foreach (BreadcrumbSegment child in _vm.GetChildFolders(seg))
            {
                flyout.Items.Add(MakeFolderItem(child));
            }
            if (flyout.Items.Count == 0)
            {
                flyout.Items.Add(new MenuItem { Header = "(empty)", IsEnabled = false });
            }
            ShowChevronFlyout(button, flyout);
        }

        private MenuItem MakeFolderItem(BreadcrumbSegment seg)
        {
            var item = new MenuItem
            {
                Header = seg.Label,
                FontWeight = seg.IsOnCurrentPath ? FontWeight.Bold : FontWeight.Normal,
            };
            item.Click += (_, _) => _vm?.NavigateToPathCommand.Execute(seg.Path);
            return item;
        }

        private void ShowChevronFlyout(Button button, MenuFlyout flyout)
        {
            CloseOpenChevron();
            _openChevron = button;
            _openFlyout = flyout;
            flyout.Closed += (_, _) =>
            {
                if (_openFlyout == flyout)
                {
                    _openFlyout = null;
                    _openChevron = null;
                }
            };
            flyout.ShowAt(button);
        }

        private void CloseOpenChevron()
        {
            MenuFlyout? f = _openFlyout;
            _openFlyout = null;
            _openChevron = null;
            f?.Hide();
        }

        // ===== 編集モード =====

        private void OnViewModelPropertyChanged(object? sender, PropertyChangedEventArgs e)
        {
            if (e.PropertyName == nameof(ContentBrowserViewModel.IsEditingPath) && _vm is { IsEditingPath: true })
            {
                Dispatcher.UIThread.Post(() =>
                {
                    PathBox.Focus();
                    PathBox.SelectAll();
                }, DispatcherPriority.Input);
            }
            else if (e.PropertyName == nameof(ContentBrowserViewModel.EditPathError))
            {
                PathBox.Classes.Set("error", _vm?.EditPathError != null);
            }
        }

        /// <summary>セグメント以外の空き領域を左クリックしたら編集モードへ。</summary>
        private void OnAddressBarPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            if (_vm == null || _vm.IsEditingPath)
            {
                return;
            }
            if (!e.GetCurrentPoint(this).Properties.IsLeftButtonPressed)
            {
                return;
            }
            bool onButton = (e.Source as Visual)?.GetSelfAndVisualAncestors().OfType<Button>().Any() ?? false;
            if (onButton)
            {
                return;
            }
            _vm.BeginEditPathCommand.Execute(null);
            e.Handled = true;
        }

        private void OnPathBoxKeyDown(object? sender, KeyEventArgs e)
        {
            if (_vm == null)
            {
                return;
            }
            if (e.Key == Key.Enter)
            {
                _vm.CommitEditPathCommand.Execute(null);
                e.Handled = true;
            }
            else if (e.Key == Key.Escape)
            {
                _vm.CancelEditPathCommand.Execute(null);
                e.Handled = true;
            }
        }

        private void OnPathBoxLostFocus(object? sender, RoutedEventArgs e)
        {
            if (_vm is { IsEditingPath: true })
            {
                _vm.CancelEditPathCommand.Execute(null);
            }
        }

        // ===== フィルタ =====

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
                // 検索欄は常時表示(項目が少なくても出す)。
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
    }
}
