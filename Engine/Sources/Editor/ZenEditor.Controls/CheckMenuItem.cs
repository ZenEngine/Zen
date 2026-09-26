using System;
using System.Linq;
using System.Runtime.CompilerServices;
using Avalonia.Controls;
using Avalonia.LogicalTree;
using Avalonia.Threading;

namespace ZenEditor.Controls
{
    /// <summary>
    /// チェック付きメニュー項目のエディタ共通の作法:
    /// <list type="bullet">
    /// <item>押してもメニューを閉じない(続けて何個も切り替えられる)。ラジオ(択一の選択)は対象外 = 選んだら閉じる。</item>
    /// <item>表示は押すたびに「状態の真実」を読み直す。項目自身のトグルや組んだ時点の値には頼らない
    /// (1 つの切り替えで他の項目も変わることがある: 例「ポストプロセス全体」を切ると Bloom も外れる)。</item>
    /// </list>
    /// 手で MenuItem を組む箇所もメニュー登録(MenuNode)経由の箇所も、ここを通す。
    /// </summary>
    public static class CheckMenuItem
    {
        private static readonly ConditionalWeakTable<MenuItem, Func<bool>> Readers = new();

        /// <summary>
        /// <paramref name="item"/> をチェック付き項目にする。<paramref name="isChecked"/> = 状態の真実(毎回呼ばれる)。
        /// 切り替えそのものは項目の Command / Click で行う(ここは表示と開いたままにする作法だけ)。
        /// </summary>
        public static MenuItem MakeCheckable(MenuItem item, Func<bool> isChecked)
        {
            item.ToggleType = MenuItemToggleType.CheckBox;
            item.StaysOpenOnClick = true;
            item.IsChecked = isChecked();
            Readers.AddOrUpdate(item, isChecked);
            // 押すと MenuItem は自分の IsChecked を先に反転し、その後で Command を実行する(Click は出ないことがある)。
            // 反転を合図に「実行が終わった後」で真実から読み直す。同じメニューの兄弟も読み直す(連動して変わる項目がある)。
            // 押し方(マウス / キーボード)にも Command の有無にも依らない。
            item.PropertyChanged += (_, e) =>
            {
                if (e.Property == MenuItem.IsCheckedProperty && !_refreshing)
                {
                    Dispatcher.UIThread.Post(() => RefreshSiblings(item));
                }
            };
            // 開き直し・検索の絞り込み解除で再表示されたとき、その間の変化を拾う。
            item.AttachedToVisualTree += (_, _) => Refresh(item);
            return item;
        }

        /// <summary>チェック付き項目を作る(見出し + 状態の読み書き)。押すと反転し、メニューは開いたまま。</summary>
        public static MenuItem Create(object header, Func<bool> isChecked, Action<bool> setChecked)
        {
            var item = new MenuItem { Header = header, Command = new Toggle(() => setChecked(!isChecked())) };
            return MakeCheckable(item, isChecked);
        }

        private static bool _refreshing;

        private static void Refresh(MenuItem item)
        {
            if (Readers.TryGetValue(item, out Func<bool>? read))
            {
                _refreshing = true; // 自分で真実へ合わせる書き込みは合図にしない
                try
                {
                    item.IsChecked = read();
                }
                finally
                {
                    _refreshing = false;
                }
            }
        }

        private sealed class Toggle : System.Windows.Input.ICommand
        {
            private readonly Action _run;

            public Toggle(Action run) => _run = run;

            public event EventHandler? CanExecuteChanged { add { } remove { } }

            public bool CanExecute(object? parameter) => true;

            public void Execute(object? parameter) => _run();
        }

        private static void RefreshSiblings(MenuItem item)
        {
            if (item.GetLogicalParent() is ILogical parent)
            {
                foreach (MenuItem sibling in parent.GetLogicalChildren().OfType<MenuItem>())
                {
                    Refresh(sibling);
                }
            }
            Refresh(item);
        }
    }
}
