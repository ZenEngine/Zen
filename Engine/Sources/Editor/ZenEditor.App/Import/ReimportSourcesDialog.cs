using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Core.Assets;

namespace ZenEditor.App.Import
{
    /// <summary>
    /// 「インポート元が外部で更新されました(SVN 等)。再インポートしますか」ダイアログ。
    /// 変更されたソースをチェック付きで一覧し、[Reimport](既定・選択分を記録済み設定で焼き直す)/
    /// [Ignore](今回の変更は無視=次に変わるまで尋ねない)/ [Later](Esc。次の契機で再度尋ねる)。
    /// </summary>
    internal sealed class ReimportSourcesDialog : Window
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
            Width = 640;
            Height = 420;
            MinWidth = 480;
            MinHeight = 280;
            WindowStartupLocation = WindowStartupLocation.CenterOwner;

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

            var reimport = new Button { Content = "Reimport", IsDefault = true, MinWidth = 90 };
            reimport.Click += (_, _) => Close(new ReimportPromptResult(ReimportPromptChoice.Reimport, Selected()));
            var ignore = new Button { Content = "Ignore", MinWidth = 90 };
            ignore.Click += (_, _) => Close(new ReimportPromptResult(ReimportPromptChoice.Ignore, outOfDate));
            var later = new Button { Content = "Later", IsCancel = true, MinWidth = 90 };
            later.Click += (_, _) => Close(ReimportPromptResult.LaterResult);

            var selectAll = new Button { Content = "All" };
            selectAll.Click += (_, _) => { foreach ((CheckBox c, _) in _rows) { c.IsChecked = true; } };
            var selectNone = new Button { Content = "None" };
            selectNone.Click += (_, _) => { foreach ((CheckBox c, _) in _rows) { c.IsChecked = false; } };

            var buttons = new DockPanel { LastChildFill = false, Margin = new Thickness(0, 12, 0, 0) };
            var left = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6, Children = { selectAll, selectNone } };
            DockPanel.SetDock(left, Avalonia.Controls.Dock.Left);
            buttons.Children.Add(left);
            var right = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, Children = { reimport, ignore, later } };
            DockPanel.SetDock(right, Avalonia.Controls.Dock.Right);
            buttons.Children.Add(right);

            var message = new TextBlock
            {
                Text = outOfDate.Count == 1
                    ? "インポート元のファイルが外部で更新されました。記録済みの設定で再インポートしますか?"
                    : $"インポート元のファイル {outOfDate.Count} 件が外部で更新されました。記録済みの設定で再インポートしますか?",
                TextWrapping = TextWrapping.Wrap,
            };

            var root = new DockPanel { Margin = new Thickness(16) };
            DockPanel.SetDock(message, Avalonia.Controls.Dock.Top);
            root.Children.Add(message);
            DockPanel.SetDock(buttons, Avalonia.Controls.Dock.Bottom);
            root.Children.Add(buttons);
            root.Children.Add(new ScrollViewer { Margin = new Thickness(0, 12, 0, 0), Content = list });
            Content = root;

            Opened += (_, _) => reimport.Focus();
        }

        private IReadOnlyList<ImportLedgerEntry> Selected() =>
            _rows.Where(r => r.Check.IsChecked == true).Select(r => r.Entry).ToList();
    }
}
