using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Controls;
using ZenEditor.Core.Assets;

namespace ZenEditor.App.Import
{
    /// <summary>
    /// 「インポート元が外部で更新されました(SVN 等)。再インポートしますか」ダイアログ。
    /// 変更されたソースをチェック付きで一覧し、[Reimport](既定・選択分を記録済み設定で焼き直す)/
    /// [Ignore](今回の変更は無視=次に変わるまで尋ねない)/ [Later](Esc。次の契機で再度尋ねる)。
    /// </summary>
    internal sealed class ReimportSourcesDialog : ZenDialogWindow
    {
        public static async Task<ReimportPromptResult> ShowAsync(Window? owner, IReadOnlyList<ImportLedgerEntry> outOfDate)
        {
            if (owner == null || outOfDate.Count == 0)
            {
                return ReimportPromptResult.LaterResult;
            }
            // × で閉じた場合は結果 null → Later。
            return await new ReimportSourcesDialog(outOfDate).ShowDialog<ReimportPromptResult?>(owner)
                ?? ReimportPromptResult.LaterResult;
        }

        private readonly List<(CheckBox Check, ImportLedgerEntry Entry)> _rows = new();

        private ReimportSourcesDialog(IReadOnlyList<ImportLedgerEntry> outOfDate)
        {
            Title = "Source Files Changed";
            // 件数が多いと縦に伸びるのでリサイズ可(ZenDialogWindow の既定は固定サイズ)。
            SizeToContent = SizeToContent.Manual;
            CanResize = true;
            Width = 640;
            Height = 420;
            MinWidth = 480;
            MinHeight = 280;

            var list = new StackPanel { Spacing = 6 };
            foreach (ImportLedgerEntry entry in outOfDate)
            {
                var check = new CheckBox
                {
                    IsChecked = true,
                    Content = new StackPanel
                    {
                        Children =
                        {
                            new TextBlock { Text = Path.GetFileName(entry.Source), FontWeight = FontWeight.SemiBold },
                            new TextBlock
                            {
                                Text = entry.Source + "  →  " + entry.TargetFolder,
                                Opacity = 0.7,
                                FontSize = 11,
                                TextTrimming = TextTrimming.CharacterEllipsis,
                            },
                        },
                    },
                };
                _rows.Add((check, entry));
                list.Children.Add(check);
            }

            Button reimport = AddButton("Reimport", ZenDialogButtonKind.Primary,
                () => Close(new ReimportPromptResult(ReimportPromptChoice.Reimport, Selected())));
            AddButton("Ignore", ZenDialogButtonKind.Secondary,
                () => Close(new ReimportPromptResult(ReimportPromptChoice.Ignore, outOfDate)));
            AddButton("Later", ZenDialogButtonKind.Cancel, () => Close(ReimportPromptResult.LaterResult));

            // 補助操作(全選択/全解除)はフッタの左端 = 主操作のボタン列と視覚的に分ける。
            var selectAll = new Button { Content = "All", MinWidth = 56 };
            selectAll.Click += (_, _) => { foreach ((CheckBox c, _) in _rows) { c.IsChecked = true; } };
            var selectNone = new Button { Content = "None", MinWidth = 56 };
            selectNone.Click += (_, _) => { foreach ((CheckBox c, _) in _rows) { c.IsChecked = false; } };
            SetFooterLeft(new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 6,
                Children = { selectAll, selectNone },
            });

            var message = new TextBlock
            {
                Text = outOfDate.Count == 1
                    ? "インポート元のファイルが外部で更新されました。記録済みの設定で再インポートしますか?"
                    : $"インポート元のファイル {outOfDate.Count} 件が外部で更新されました。記録済みの設定で再インポートしますか?",
                TextWrapping = TextWrapping.Wrap,
            };

            var root = new DockPanel();
            DockPanel.SetDock(message, Avalonia.Controls.Dock.Top);
            root.Children.Add(message);
            root.Children.Add(new ScrollViewer { Margin = new Thickness(0, 12, 0, 0), Content = list });
            SetBody(root);

            Opened += (_, _) => reimport.Focus();
        }

        private IReadOnlyList<ImportLedgerEntry> Selected() =>
            _rows.Where(r => r.Check.IsChecked == true).Select(r => r.Entry).ToList();
    }
}
