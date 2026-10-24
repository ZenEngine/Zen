using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Controls.Templates;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.VisualTree;

namespace ZenEditor.UI
{
    /// <summary>
    /// SearchPalette の 1 項目(汎用: 表示名 + 実行 + 任意の副情報)。
    /// <see cref="GetIsChecked"/>/<see cref="SetIsChecked"/> を与えるとチェック可能項目になり、
    /// クリック/Enter は「実行して閉じる」ではなく「トグルして開いたまま」になる(multi-select 用)。
    /// </summary>
    public sealed class SearchPaletteItem
    {
        public required string DisplayName { get; init; }

        /// <summary>右側に淡色表示する副情報(カテゴリ等)。null なら出さない。</summary>
        public string? Detail { get; init; }

        /// <summary>単発実行項目のアクション(実行後にパレットは閉じる)。チェック項目では不要。</summary>
        public Action? Execute { get; init; }

        /// <summary>チェック状態の読み取り(非 null でチェック可能項目になる)。</summary>
        public Func<bool>? GetIsChecked { get; init; }

        /// <summary>チェック状態の書き込み(トグル時に呼ばれる)。</summary>
        public Action<bool>? SetIsChecked { get; init; }

        /// <summary>チェック可能項目か(トグル+stay-open 挙動)。</summary>
        public bool IsCheckable => GetIsChecked != null;
    }

    /// <summary>パレット下部に並べる汎用アクション(Clear 等)。実行後も開いたまま、チェック表示は再読込される。</summary>
    public sealed class SearchPaletteAction
    {
        public required string Label { get; init; }
        public required Action Execute { get; init; }
    }

    /// <summary>SearchPalette の表示オプション。</summary>
    public sealed class SearchPaletteOptions
    {
        /// <summary>
        /// 検索欄をこの項目数<b>超過</b>のときだけ表示する(メニュー検索と同じ思想。
        /// 例: <c>ZenEditor.UI.MenuSearch.DefaultThreshold</c>)。null = 常時表示(既定)。
        /// </summary>
        public int? SearchThreshold { get; init; }

        /// <summary>下部に並べるアクション(右寄せ)。null/空 = フッタなし。</summary>
        public IReadOnlyList<SearchPaletteAction>? FooterActions { get; init; }
    }

    /// <summary>フィルタの純関数(テスト対象)。部分一致・大文字小文字無視。空クエリは全件。</summary>
    public static class SearchPaletteFilter
    {
        public static IReadOnlyList<SearchPaletteItem> Filter(
            IReadOnlyList<SearchPaletteItem> items, string? query)
        {
            if (string.IsNullOrWhiteSpace(query))
            {
                return items;
            }
            string q = query.Trim();
            return items
                .Where(i => i.DisplayName.Contains(q, StringComparison.OrdinalIgnoreCase))
                .ToList();
        }
    }

    /// <summary>
    /// 検索ボックス + フィルタ済みリスト + キーボードナビの共通ウィジェット。
    /// ノード追加パレット等、「大量の候補から絞って 1 つ実行」する場面に使う。
    /// 開いたら検索欄(非表示時はリスト)に即フォーカス。↑↓=選択移動 / Enter=実行 or トグル /
    /// Esc=閉じる(<see cref="CloseRequested"/>)。フィルタは <see cref="SearchPaletteFilter"/>(純関数)、
    /// ここは表示と入力の配線のみ。
    /// </summary>
    public sealed class SearchPalette : Border
    {
        private readonly IReadOnlyList<SearchPaletteItem> _items;
        private readonly TextBox _box;
        private readonly ListBox _list;

        /// <summary>項目実行後 / Esc で発火。ホスト(Flyout 等)がこれで閉じる。チェックのトグルでは発火しない。</summary>
        public event Action? CloseRequested;

        public SearchPalette(IReadOnlyList<SearchPaletteItem> items)
            : this(items, options: null)
        {
        }

        public SearchPalette(IReadOnlyList<SearchPaletteItem> items, SearchPaletteOptions? options)
        {
            _items = items;

            _box = new TextBox
            {
                Watermark = "Search...",
                Margin = new Thickness(4, 4, 4, 2),
                // 閾値指定時は項目数が超過するまで検索欄を出さない(メニュー検索と同じ思想)。
                IsVisible = options?.SearchThreshold is not { } threshold || items.Count > threshold,
            };
            SearchBox.SetIsClearable(_box, true);
            _list = new ListBox
            {
                MaxHeight = 320,
                Margin = new Thickness(4, 0, 4, 4),
                ItemsSource = items,
                ItemTemplate = new FuncDataTemplate<SearchPaletteItem>(
                    (item, _) => item == null ? null : BuildRow(item)),
            };
            if (items.Count > 0)
            {
                _list.SelectedIndex = 0;
            }

            var panel = new StackPanel { Children = { _box, _list } };
            if (options?.FooterActions is { Count: > 0 } actions)
            {
                var footer = new StackPanel
                {
                    Orientation = Orientation.Horizontal,
                    HorizontalAlignment = HorizontalAlignment.Right,
                    Spacing = 4,
                    Margin = new Thickness(4, 0, 4, 4),
                };
                foreach (SearchPaletteAction action in actions)
                {
                    var button = new Button { Content = action.Label };
                    button.Click += (_, _) =>
                    {
                        action.Execute();
                        RefreshCheckStates(); // Clear 等がチェック状態を外から変えたら表示へ反映
                    };
                    footer.Children.Add(button);
                }
                panel.Children.Add(footer);
            }

            MinWidth = 220;
            Child = panel;

            _box.TextChanged += (_, _) => Refilter();
            _box.KeyDown += OnBoxKeyDown;
            _list.KeyDown += OnListKeyDown;
            // クリック(左ボタン release)で実行/トグル。選択変更(押下/キー)では実行しない。
            _list.AddHandler(PointerReleasedEvent, OnListPointerReleased, handledEventsToo: true);

            // 開いたら検索欄(非表示ならリスト)へ即フォーカス。
            AttachedToVisualTree += (_, _) => Avalonia.Threading.Dispatcher.UIThread.Post(
                () => { if (_box.IsVisible) { _box.Focus(); } else { _list.Focus(); } },
                Avalonia.Threading.DispatcherPriority.Input);
        }

        /// <summary>現在リストに出ている(フィルタ済みの)項目。テスト用にも公開。</summary>
        public IReadOnlyList<SearchPaletteItem> VisibleItems =>
            (IReadOnlyList<SearchPaletteItem>)_list.ItemsSource!;

        /// <summary>検索欄が表示されているか(閾値モードの検証用)。</summary>
        public bool IsSearchBoxVisible => _box.IsVisible;

        private static Control BuildRow(SearchPaletteItem item)
        {
            var panel = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 8,
            };
            if (item.IsCheckable)
            {
                // 表示専用(トグルは行クリック/Enter に一本化。CheckBox 自体のクリックと二重にしない)。
                panel.Children.Add(new CheckBox
                {
                    IsChecked = item.GetIsChecked!(),
                    IsHitTestVisible = false,
                    MinWidth = 0,
                    Padding = new Thickness(0),
                });
            }
            panel.Children.Add(new TextBlock
            {
                Text = item.DisplayName,
                VerticalAlignment = VerticalAlignment.Center,
            });
            if (!string.IsNullOrEmpty(item.Detail))
            {
                panel.Children.Add(new TextBlock
                {
                    Text = item.Detail,
                    Opacity = 0.6,
                    VerticalAlignment = VerticalAlignment.Center,
                });
            }
            return panel;
        }

        private void Refilter()
        {
            IReadOnlyList<SearchPaletteItem> filtered = SearchPaletteFilter.Filter(_items, _box.Text);
            _list.ItemsSource = filtered;
            _list.SelectedIndex = filtered.Count > 0 ? 0 : -1;
        }

        // 検索欄フォーカスのまま ↑↓ で選択を動かし、Enter で選択(なければ先頭)を実行する。
        private void OnBoxKeyDown(object? sender, KeyEventArgs e)
        {
            switch (e.Key)
            {
                case Key.Down:
                    MoveSelection(+1);
                    e.Handled = true;
                    break;
                case Key.Up:
                    MoveSelection(-1);
                    e.Handled = true;
                    break;
                case Key.Enter:
                    ExecuteSelected();
                    e.Handled = true;
                    break;
                case Key.Escape:
                    CloseRequested?.Invoke();
                    e.Handled = true;
                    break;
            }
        }

        private void OnListKeyDown(object? sender, KeyEventArgs e)
        {
            switch (e.Key)
            {
                case Key.Enter:
                    ExecuteSelected();
                    e.Handled = true;
                    break;
                // Space はチェック項目のトグル(CheckBox の慣習)。単発実行項目では何もしない。
                case Key.Space when _list.SelectedItem is SearchPaletteItem { IsCheckable: true } checkable:
                    ExecuteItem(checkable);
                    e.Handled = true;
                    break;
                case Key.Escape:
                    CloseRequested?.Invoke();
                    e.Handled = true;
                    break;
            }
        }

        private void OnListPointerReleased(object? sender, PointerReleasedEventArgs e)
        {
            if (e.InitialPressMouseButton != MouseButton.Left)
            {
                return;
            }
            ListBoxItem? container = (e.Source as Visual)?
                .GetSelfAndVisualAncestors().OfType<ListBoxItem>().FirstOrDefault();
            if (container?.DataContext is SearchPaletteItem item)
            {
                ExecuteItem(item);
                e.Handled = true;
            }
        }

        private void MoveSelection(int delta)
        {
            int count = VisibleItems.Count;
            if (count == 0)
            {
                return;
            }
            int next = Math.Clamp(_list.SelectedIndex + delta, 0, count - 1);
            _list.SelectedIndex = next;
            _list.ScrollIntoView(next);
        }

        private void ExecuteSelected()
        {
            if (_list.SelectedItem is SearchPaletteItem selected)
            {
                ExecuteItem(selected);
            }
            else if (VisibleItems.Count > 0)
            {
                ExecuteItem(VisibleItems[0]);
            }
        }

        // 単発実行項目: 先に閉じてから実行(実行がダイアログ等を開いてもフォーカスが取り合いにならない)。
        // チェック項目: トグルして開いたまま(multi-select)。
        private void ExecuteItem(SearchPaletteItem item)
        {
            if (item.IsCheckable)
            {
                item.SetIsChecked?.Invoke(!item.GetIsChecked!());
                RefreshCheckState(item);
                return;
            }
            CloseRequested?.Invoke();
            item.Execute?.Invoke();
        }

        /// <summary>1 項目分のチェック表示を実体(GetIsChecked)から再読込する。</summary>
        private void RefreshCheckState(SearchPaletteItem item)
        {
            CheckBox? check = (_list.ContainerFromItem(item) as Visual)?
                .GetVisualDescendants().OfType<CheckBox>().FirstOrDefault();
            if (check != null)
            {
                check.IsChecked = item.GetIsChecked!();
            }
        }

        /// <summary>全項目のチェック表示を再読込する(フッタの Clear 等、外からの一括変更後)。</summary>
        private void RefreshCheckStates()
        {
            foreach (SearchPaletteItem item in VisibleItems)
            {
                if (item.IsCheckable)
                {
                    RefreshCheckState(item);
                }
            }
        }

        /// <summary>
        /// ポインタ位置(既定)に Flyout で開く。項目実行 / Esc / 外側クリックで閉じる。
        /// <paramref name="passThroughDismiss"/> = true なら、閉じるための外側クリックを下の要素へも届ける
        /// (閉じる操作に 1 回ぶんの空振りを要求しない。ついでに開いたパレット向け)。
        /// </summary>
        public static FlyoutBase ShowAt(
            Control target, IReadOnlyList<SearchPaletteItem> items, bool showAtPointer = true,
            bool passThroughDismiss = false)
        {
            var palette = new SearchPalette(items);
            var flyout = new Flyout
            {
                Content = palette,
                Placement = PlacementMode.Pointer,
                OverlayDismissEventPassThrough = passThroughDismiss,
            };
            palette.CloseRequested += () => flyout.Hide();
            flyout.ShowAt(target, showAtPointer);
            return flyout;
        }
    }
}
