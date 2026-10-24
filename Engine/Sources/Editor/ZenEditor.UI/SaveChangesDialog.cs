using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Controls;

namespace ZenEditor.UI
{
    /// <summary>
    /// 未保存の変更がある状態で閉じようとしたときの 3 択。
    /// <b><see cref="Cancel"/> を 0 にしてある</b>: <c>ShowDialog&lt;T&gt;</c> は結果を設定せずに閉じられた
    /// (× ボタン / Esc)ときに default(T) を返すので、既定が「取り消し」= 変更が消えない側になる。
    /// </summary>
    public enum SaveChangesChoice
    {
        Cancel = 0,
        Save,
        Discard,
    }

    /// <summary>一覧の 1 行(未保存のアセット 1 件)。<paramref name="Detail"/> = 補足(パス・種類など。空なら出さない)。</summary>
    public sealed record SaveChangesEntry(string Label, string? Detail = null);

    /// <summary>
    /// ダイアログの答え。<see cref="Selected"/> = <see cref="SaveChangesChoice.Save"/> のとき保存する行の番号
    /// (<see cref="SaveChangesDialog.ShowAsync"/> に渡した一覧の添字。チェックの外れた行は保存しない = 捨てる)。
    /// 既定値(結果を設定せずに閉じた)は Cancel。
    /// </summary>
    public readonly record struct SaveChangesResult(SaveChangesChoice Choice, IReadOnlyList<int>? Selected)
    {
        public IReadOnlyList<int> SelectedOrEmpty => Selected ?? System.Array.Empty<int>();
    }

    /// <summary>
    /// 未保存確認のモーダル(コードのみ)。未保存のアセットをチェックボックス付きの一覧で出し(既定は全部チェック)、
    /// 「保存して続行」はチェックした行だけを保存する。枠・余白・ボタン配置は <see cref="ZenDialogWindow"/>(エディタ共通)。
    /// </summary>
    public sealed class SaveChangesDialog : ZenDialogWindow
    {
        private readonly List<CheckBox> _rows = new();
        private readonly CheckBox _all;
        private readonly Button _save;
        private bool _syncingAll;
        private bool _partial; // 一部だけチェックされている(「すべて選択」は不定の表示)

        public static Task<SaveChangesResult> ShowAsync(
            Window? owner, string title, string message, IReadOnlyList<SaveChangesEntry> entries)
        {
            if (owner == null)
            {
                return Task.FromResult(new SaveChangesResult(SaveChangesChoice.Cancel, null));
            }
            return new SaveChangesDialog(title, message, entries).ShowDialog<SaveChangesResult>(owner);
        }

        /// <summary>今チェックされている行の番号(一覧の添字の昇順)。</summary>
        public IReadOnlyList<int> CheckedIndices =>
            _rows.Select((row, index) => (row, index)).Where(static p => p.row.IsChecked == true).Select(static p => p.index).ToArray();

        public SaveChangesDialog(string title, string message, IReadOnlyList<SaveChangesEntry> entries)
        {
            Title = title;
            Width = 560;
            SizeToContent = SizeToContent.Height;

            var list = new StackPanel { Spacing = 2 };
            foreach (SaveChangesEntry entry in entries)
            {
                var text = new StackPanel { Orientation = Orientation.Vertical };
                text.Children.Add(new TextBlock { Text = entry.Label, TextTrimming = TextTrimming.CharacterEllipsis });
                if (!string.IsNullOrEmpty(entry.Detail))
                {
                    text.Children.Add(new TextBlock
                    {
                        Text = entry.Detail,
                        Opacity = 0.6,
                        FontSize = 11,
                        TextTrimming = TextTrimming.CharacterEllipsis,
                    });
                }
                var row = new CheckBox { IsChecked = true, Content = text, Padding = new Thickness(4, 1) };
                ToolTip.SetTip(row, string.IsNullOrEmpty(entry.Detail) ? entry.Label : $"{entry.Label}\n{entry.Detail}");
                row.IsCheckedChanged += (_, _) => OnRowChanged();
                _rows.Add(row);
                list.Children.Add(row);
            }

            // 全部の切り替え(行の状態から「一部」も表す)。
            _all = new CheckBox { IsChecked = true, Content = "すべて選択", FontWeight = FontWeight.SemiBold };
            _all.IsCheckedChanged += (_, _) => OnAllChanged();

            var body = new StackPanel
            {
                Spacing = 8,
                Children =
                {
                    new TextBlock { Text = message, TextWrapping = TextWrapping.Wrap },
                    _all,
                    new Border
                    {
                        BorderThickness = new Thickness(1),
                        BorderBrush = new SolidColorBrush(Color.FromArgb(0x40, 0x80, 0x80, 0x80)),
                        CornerRadius = new CornerRadius(3),
                        Padding = new Thickness(4),
                        Child = new ScrollViewer { MaxHeight = 280, Content = list },
                    },
                    new TextBlock
                    {
                        Text = "チェックを外したアセットの変更は保存されずに破棄されます。",
                        TextWrapping = TextWrapping.Wrap,
                        Opacity = 0.7,
                        FontSize = 11,
                    },
                },
            };
            SetBody(body);

            _save = AddButton("保存して続行", ZenDialogButtonKind.Primary,
                () => Close(new SaveChangesResult(SaveChangesChoice.Save, CheckedIndices)));
            AddButton("保存しない", ZenDialogButtonKind.Secondary,
                () => Close(new SaveChangesResult(SaveChangesChoice.Discard, System.Array.Empty<int>())));
            Button cancel = AddButton("キャンセル", ZenDialogButtonKind.Cancel,
                () => Close(new SaveChangesResult(SaveChangesChoice.Cancel, null)));

            // 既定の focus は取り消し側(Enter は「保存して続行」= Primary に結線済み)。
            Opened += (_, _) => cancel.Focus();
            OnRowChanged();
        }

        private void OnAllChanged()
        {
            if (_syncingAll)
            {
                return;
            }
            // 一部だけのときに押したら全部チェック(不定 → 外す、にしない: 押した直後に全部消えると驚く)。
            bool check = _partial || _all.IsChecked == true;
            foreach (CheckBox row in _rows)
            {
                row.IsChecked = check;
            }
        }

        // 行が変わった: 「すべて選択」の表示(全部 / 一部 / なし)と、保存ボタンの文言を合わせる。
        private void OnRowChanged()
        {
            int count = _rows.Count(static r => r.IsChecked == true);
            _syncingAll = true;
            try
            {
                _partial = count > 0 && count < _rows.Count;
                _all.IsChecked = count == _rows.Count ? true : count == 0 ? false : null;
            }
            finally
            {
                _syncingAll = false;
            }
            // 0 件なら「保存して続行」は何も保存せずに続行する = 保存しないと同じ。誤解がないよう文言で示す。
            _save.Content = count == 0 ? "保存せずに続行" : count == _rows.Count ? "保存して続行" : $"選択した {count} 件を保存して続行";
        }
    }
}
