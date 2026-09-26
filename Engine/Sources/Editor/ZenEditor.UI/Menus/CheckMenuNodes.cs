using System.Collections.Generic;
using System.Windows.Input;

namespace ZenEditor.UI
{
    /// <summary>
    /// チェック式の項目列(<see cref="SearchPaletteItem"/>: 表示名 + 状態の読み書き + カテゴリ)を、共通メニューの
    /// ノード列へ変える。カテゴリ(<see cref="SearchPaletteItem.Detail"/>)は出てきた順にセクション見出しになる
    /// (表示フラグのドロップダウンを右クリックメニューと同じ見た目・作法にする)。
    /// チェック項目は押しても閉じない(<c>ZenEditor.Controls.CheckMenuItem</c>)。項目が多ければ検索欄が付く
    /// (<see cref="AvaloniaMenuFactory.BuildItemsWithSearch"/>)。
    /// </summary>
    public static class CheckMenuNodes
    {
        public static IReadOnlyList<MenuNode> FromItems(IEnumerable<SearchPaletteItem> items)
        {
            var nodes = new List<MenuNode>();
            string? currentCategory = null;
            foreach (SearchPaletteItem item in items)
            {
                if (nodes.Count == 0 || item.Detail != currentCategory)
                {
                    if (!string.IsNullOrEmpty(item.Detail))
                    {
                        nodes.Add(MenuNode.SectionHeader(item.Detail));
                    }
                    else if (nodes.Count > 0)
                    {
                        nodes.Add(MenuNode.Separator); // カテゴリ無しの塊は見出し無しの区切り
                    }
                    currentCategory = item.Detail;
                }
                nodes.Add(ToNode(item));
            }
            return nodes;
        }

        private static MenuNode ToNode(SearchPaletteItem item)
        {
            if (item.GetIsChecked is { } get && item.SetIsChecked is { } set)
            {
                return new MenuNode
                {
                    Label = item.DisplayName,
                    IsChecked = get(),
                    ReadIsChecked = get,
                    Command = new Run(() => set(!get())),
                };
            }
            return new MenuNode
            {
                Label = item.DisplayName,
                Command = item.Execute is { } execute ? new Run(execute) : null,
                IsEnabled = item.Execute != null,
            };
        }

        private sealed class Run : ICommand
        {
            private readonly System.Action _run;

            public Run(System.Action run) => _run = run;

            public event System.EventHandler? CanExecuteChanged { add { } remove { } }

            public bool CanExecute(object? parameter) => true;

            public void Execute(object? parameter) => _run();
        }
    }
}
