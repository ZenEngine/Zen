using System.Collections.ObjectModel;
using Avalonia;
using Avalonia.Controls.Presenters;
using Avalonia.Controls.Templates;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.LogicalTree;
using Avalonia.VisualTree;

namespace ZenEditor.UI
{
    /// <summary>
    /// メニュー先頭の検索行と、検索中の「平坦リスト入れ替え」を担う(UE の MultiBox 検索と同型)。
    /// 一致判定そのものは <see cref="MenuSearch"/>(純関数)側。
    ///
    /// Avalonia の罠対応: MenuItem 内の TextBox は素直に置くとクリックでメニューが閉じる。
    /// 検索行は <c>StaysOpenOnClick=true</c> の MenuItem(Header=TextBox)にして閉じを抑止し、
    /// ↑↓/Enter/Esc は TextBox 側の KeyDown で捌く。
    /// </summary>
    internal static class MenuSearchRow
    {
        /// <summary>検索行専用テンプレート: ヘッダ(TextBox)をメニュー幅いっぱいに置く。余白は通常項目と揃える。</summary>
        private static readonly FuncControlTemplate<MenuItem> SearchRowTemplate = new((item, _) =>
            new ContentPresenter
            {
                [!ContentPresenter.ContentProperty] = item[!MenuItem.HeaderProperty],
                Margin = new Thickness(11, 4, 11, 4),
                HorizontalAlignment = HorizontalAlignment.Stretch,
                HorizontalContentAlignment = HorizontalAlignment.Stretch,
                VerticalAlignment = VerticalAlignment.Center,
            });

        /// <summary>
        /// 通常項目列の先頭へ検索行を挿入した ItemsSource を作る。
        /// 検索欄が空: 検索行 + 通常の階層メニュー / 入力あり: 検索行 + 全階層 flatten の一致だけ。
        /// </summary>
        internal static ObservableCollection<Control> WrapWithSearch(
            IReadOnlyList<MenuNode> nodes, List<Control> normalItems)
        {
            var box = new TextBox { Watermark = "Search...", MinWidth = 160, HorizontalAlignment = HorizontalAlignment.Stretch };
            SearchBox.SetIsClearable(box, true);
            var row = new MenuItem
            {
                Header = box,
                StaysOpenOnClick = true, // クリックでメニューを閉じない。
                // 既定の MenuItem テンプレートは「アイコン | ヘッダ | ショートカット | サブメニュー矢印」の列を
                // SharedSizeGroup で兄弟項目と共有するため、兄弟にショートカット/サブメニューがあると検索欄の
                // 右側にその列幅ぶんの空きが残る。検索行はヘッダだけを全幅に出す専用テンプレートにする。
                Template = SearchRowTemplate,
            };

            var items = new ObservableCollection<Control> { row };
            foreach (Control c in normalItems)
            {
                items.Add(c);
            }

            // 検索欄の内容に応じて、検索行(先頭)以外を丸ごと入れ替える。
            void Rebuild()
            {
                while (items.Count > 1)
                {
                    items.RemoveAt(items.Count - 1);
                }
                if (string.IsNullOrWhiteSpace(box.Text))
                {
                    foreach (Control c in normalItems)
                    {
                        items.Add(c);
                    }
                    return;
                }
                foreach (MenuSearchMatch m in MenuSearch.Filter(nodes, box.Text))
                {
                    items.Add(BuildMatchItem(m));
                }
            }

            // TextChanged(routed event)は視覚ツリー未接続だと届かないことがあるため、
            // プロパティ変更を直接購読する(接続状態に依存しない)。
            box.PropertyChanged += (_, e) =>
            {
                if (e.Property == TextBox.TextProperty)
                {
                    Rebuild();
                }
            };

            box.KeyDown += (_, e) =>
            {
                switch (e.Key)
                {
                    case Key.Down: // ↓ で最初の項目へ。
                        items.Skip(1).OfType<MenuItem>().FirstOrDefault(mi => mi.IsEffectivelyEnabled)
                            ?.Focus(NavigationMethod.Directional);
                        e.Handled = true;
                        break;

                    case Key.Enter: // 一致が 1 件だけならそれを実行して閉じる。
                        IReadOnlyList<MenuSearchMatch> matches = MenuSearch.Filter(nodes, box.Text);
                        if (matches.Count == 1 && matches[0].Node.Command is { } cmd && cmd.CanExecute(null))
                        {
                            CloseOwnerMenu(row);
                            cmd.Execute(null);
                        }
                        e.Handled = true;
                        break;

                    case Key.Escape: // メニューを閉じる。
                        CloseOwnerMenu(row);
                        e.Handled = true;
                        break;
                }
            };

            // 開いたら検索欄へフォーカス / 閉じたら次回に備えてクリア(プロパティ購読経由で通常リストへ復元)。
            row.AttachedToVisualTree += (_, _) => Avalonia.Threading.Dispatcher.UIThread.Post(
                () => box.Focus(), Avalonia.Threading.DispatcherPriority.Input);
            // detach の**最中**に Text を空にすると Rebuild が ItemsSource を入れ替え、サブメニュー付き項目の
            // Popup が「Target control is not in the same tree as the popup parent」で落ちる
            // (検索文字あり → メニューを閉じる、で再現)。クリアはツリー操作が終わった後へ遅延させる。
            row.DetachedFromVisualTree += (_, _) => Avalonia.Threading.Dispatcher.UIThread.Post(() =>
            {
                if (row.GetVisualRoot() == null) // 再アタッチ済み(別窓へ移動等)なら触らない
                {
                    box.Text = string.Empty;
                }
            }, Avalonia.Threading.DispatcherPriority.Background);

            // メニューバーの罠: ドロップダウンを開くとメニューの選択機構が検索行 MenuItem 自体へ
            // フォーカスを与え、上の Post による TextBox フォーカスを上書きする(=キーが入らない)。
            // 行自身がフォーカスを受けたら常に TextBox へ流す(Source が TextBox のバブルは対象外)。
            row.GotFocus += (_, e) =>
            {
                if (ReferenceEquals(e.Source, row))
                {
                    Avalonia.Threading.Dispatcher.UIThread.Post(
                        () => box.Focus(), Avalonia.Threading.DispatcherPriority.Input);
                }
            };

            return items;
        }

        /// <summary>flatten 表示の 1 項目。親パスは「(Edit &gt; History)」風の淡色サフィックスで示す。</summary>
        private static MenuItem BuildMatchItem(MenuSearchMatch m)
        {
            object header = string.IsNullOrEmpty(m.Path)
                ? m.Node.Label
                : new StackPanel
                {
                    Orientation = Orientation.Horizontal,
                    Spacing = 8,
                    Children =
                    {
                        new TextBlock { Text = m.Node.Label },
                        new TextBlock { Text = "(" + m.Path + ")", Opacity = 0.6 },
                    },
                };

            var item = new MenuItem
            {
                Header = header,
                IsEnabled = m.Node.IsEnabled,
                Command = m.Node.Command,
            };
            if (m.Node.IsChecked is { } isChecked)
            {
                ZenEditor.Controls.CheckMenuItem.MakeCheckable(item, m.Node.ReadIsChecked ?? (() => isChecked));
            }
            if (m.Node.InputGesture is { } chord)
            {
                item.InputGesture = KeyChordInterop.ToGesture(chord);
            }
            return item;
        }

        /// <summary>検索行が載っているメニュー(メニューバー/コンテキスト共通)を閉じる。</summary>
        private static void CloseOwnerMenu(Control anchor) =>
            anchor.FindLogicalAncestorOfType<MenuBase>()?.Close();
    }
}
