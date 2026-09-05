using System;
using System.IO;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection.Config;
using ZenEditor.UI;

namespace ZenEditor.App.Import
{
    /// <summary>
    /// インポート設定ダイアログ(コードのみ)。上にソース/取り込み先、中央に
    /// options の PropertyGrid(<see cref="DetailPanel.Views.DetailPanel"/> + write-through の <see cref="NativeTarget"/>)、
    /// 下に [Reset to Defaults] … [Import] [Import All] [Cancel]。<b>既定 = Import</b>(Enter)、Esc = Cancel。
    /// options はその場で書き換える(呼び出し側の <see cref="ImportPromptRequest.Options"/> が結果)。
    /// </summary>
    internal sealed class ImportOptionsDialog : Window
    {
        public static Task<ImportPromptChoice> ShowAsync(
            Window? owner, ImportPromptRequest request, Func<object?> createDefaults,
            IPropertyEditorRegistry editors, IClipboardService? clipboard)
        {
            if (owner == null)
            {
                return Task.FromResult(ImportPromptChoice.Import); // 窓が無い = 無対話で進む
            }
            return new ImportOptionsDialog(request, createDefaults, editors, clipboard).ShowDialog<ImportPromptChoice>(owner);
        }

        private ImportOptionsDialog(
            ImportPromptRequest request, Func<object?> createDefaults,
            IPropertyEditorRegistry editors, IClipboardService? clipboard)
        {
            string fileName = Path.GetFileName(request.SourcePath);
            Title = (request.IsReimport ? "Reimport Options - " : "Import Options - ") + fileName;
            Width = 560;
            Height = 520;
            MinWidth = 420;
            MinHeight = 320;
            WindowStartupLocation = WindowStartupLocation.CenterOwner;

            // ---- PropertyGrid(options の型を reflection で列挙。Undo なし・選択は隔離)。 ----
            ConfigSchema schema = ConfigReflector.BuildSchema(request.Options.GetType());
            var details = new DetailPanelViewModel(
                undo: null, schema.Registry, new SelectionService(), clipboard, editors: editors);
            details.SetObject(schema.Root, new NativeTarget(request.Options));
            var grid = new DetailPanel.Views.DetailPanel { DataContext = details };

            // ---- ヘッダ: ファイル名(太字)/ソースパス/取り込み先。 ----
            var header = new StackPanel
            {
                Spacing = 2,
                Children =
                {
                    new TextBlock { Text = fileName, FontWeight = FontWeight.Bold, FontSize = 14 },
                    new TextBlock
                    {
                        Text = request.SourcePath,
                        Opacity = 0.7,
                        TextWrapping = TextWrapping.Wrap,
                        TextTrimming = TextTrimming.CharacterEllipsis,
                    },
                    new TextBlock { Text = "→ " + request.TargetFolderVirtual, Opacity = 0.7 },
                },
            };

            // ---- ボタン列。 ----
            var reset = new Button { Content = "Reset to Defaults", MinWidth = 120 };
            reset.Click += (_, _) =>
            {
                if (createDefaults() is { } defaults && defaults.GetType() == request.Options.GetType())
                {
                    ImportOptionsJson.CopyInto(defaults, request.Options);
                    details.Refresh(); // write-through 対象を書き換えたので行を作り直す
                }
            };
            var import = new Button
            {
                Content = request.IsReimport ? "Reimport" : "Import",
                IsDefault = true,
                MinWidth = 90,
            };
            import.Click += (_, _) => Close(ImportPromptChoice.Import);
            var importAll = new Button
            {
                Content = $"Import All ({request.RemainingCount + 1})",
                MinWidth = 90,
                IsVisible = request.RemainingCount > 0,
            };
            importAll.Click += (_, _) => Close(ImportPromptChoice.ImportAll);
            var cancel = new Button { Content = "Cancel", IsCancel = true, MinWidth = 90 };
            cancel.Click += (_, _) => Close(ImportPromptChoice.Cancel);

            var buttons = new DockPanel { LastChildFill = false };
            DockPanel.SetDock(reset, Avalonia.Controls.Dock.Left);
            buttons.Children.Add(reset);
            var right = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 8,
                Children = { import, importAll, cancel },
            };
            DockPanel.SetDock(right, Avalonia.Controls.Dock.Right);
            buttons.Children.Add(right);

            var root = new DockPanel { Margin = new Thickness(16) };
            DockPanel.SetDock(header, Avalonia.Controls.Dock.Top);
            root.Children.Add(header);
            DockPanel.SetDock(buttons, Avalonia.Controls.Dock.Bottom);
            buttons.Margin = new Thickness(0, 12, 0, 0);
            root.Children.Add(buttons);
            root.Children.Add(new ScrollViewer
            {
                Margin = new Thickness(0, 12, 0, 0),
                Content = grid,
            });
            Content = root;

            Opened += (_, _) => import.Focus();
        }
    }
}
