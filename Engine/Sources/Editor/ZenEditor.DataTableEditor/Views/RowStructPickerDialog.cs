using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using ZenEditor.DataTable;
using ZenEditor.Reflection;

namespace ZenEditor.DataTableEditor.Views
{
    /// <summary>
    /// "New > Data Table" の行構造体ピッカー(UE の「Pick Row Structure」相当)。
    /// 上=検索、中=候補(C++ 反射構造体。先頭に「None (free columns)」)、下=選んだ構造体から写る列のプレビュー。
    /// OK で <see cref="DataTableCreateOptions"/> をその場で埋めて true、キャンセルは false。
    /// </summary>
    internal sealed class RowStructPickerDialog : Window
    {
        private const string NoneLabel = "None (free columns)";

        private readonly TypeRegistry? _registry;
        private readonly DataTableCreateOptions _options;
        private readonly List<ZnStruct> _candidates;
        private readonly TextBox _search;
        private readonly ListBox _list;
        private readonly TextBlock _preview;
        private readonly Button _ok;

        private RowStructPickerDialog(TypeRegistry? registry, DataTableCreateOptions options, string targetFolder)
        {
            _registry = registry;
            _options = options;
            _candidates = registry != null ? DataTableRowStructBinding.Candidates(registry) : new List<ZnStruct>();

            Title = "Pick Row Structure";
            Width = 480;
            Height = 520;
            MinWidth = 360;
            MinHeight = 320;
            WindowStartupLocation = WindowStartupLocation.CenterOwner;

            _search = new TextBox { Watermark = "Search structures…" };
            _search.TextChanged += (_, _) => Populate();
            _list = new ListBox();
            _list.ItemTemplate = new Avalonia.Controls.Templates.FuncDataTemplate<object>((item, _) =>
                new TextBlock { Text = item is ZnStruct zs ? zs.Name : item?.ToString() ?? string.Empty });
            _list.SelectionChanged += (_, _) => UpdatePreview();
            _list.DoubleTapped += (_, _) => { if (_ok.IsEnabled) { Accept(); } };
            _preview = new TextBlock { Opacity = 0.8, TextWrapping = Avalonia.Media.TextWrapping.Wrap };
            _ok = new Button { Content = "Create", IsDefault = true, MinWidth = 90 };
            _ok.Click += (_, _) => Accept();
            var cancel = new Button { Content = "Cancel", IsCancel = true, MinWidth = 90 };
            cancel.Click += (_, _) => Close(false);

            var root = new Grid
            {
                Margin = new Thickness(12),
                RowDefinitions = new RowDefinitions("Auto,Auto,*,Auto,Auto"),
            };
            var header = new TextBlock
            {
                Text = $"Row structure for the new Data Table in {targetFolder}",
                Opacity = 0.7,
                Margin = new Thickness(0, 0, 0, 8),
                TextWrapping = Avalonia.Media.TextWrapping.Wrap,
            };
            Grid.SetRow(header, 0);
            Grid.SetRow(_search, 1);
            Grid.SetRow(_list, 2);
            _list.Margin = new Thickness(0, 8);
            var previewBorder = new Border
            {
                Padding = new Thickness(8),
                MinHeight = 72,
                Background = new Avalonia.Media.SolidColorBrush(Avalonia.Media.Color.Parse("#1F2A2A2A")),
                Child = _preview,
            };
            Grid.SetRow(previewBorder, 3);
            var buttons = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                HorizontalAlignment = HorizontalAlignment.Right,
                Spacing = 8,
                Margin = new Thickness(0, 12, 0, 0),
                Children = { _ok, cancel },
            };
            Grid.SetRow(buttons, 4);
            root.Children.Add(header);
            root.Children.Add(_search);
            root.Children.Add(_list);
            root.Children.Add(previewBorder);
            root.Children.Add(buttons);
            Content = root;

            Populate();
            Opened += (_, _) => _search.Focus();
        }

        /// <summary>候補が無いときは None を選んだのと同じ(ダイアログを出さず true)。</summary>
        public static Task<bool> ShowAsync(Window? owner, TypeRegistry? registry, DataTableCreateOptions options, string targetFolder)
        {
            if (owner == null) { return Task.FromResult(true); } // 窓が無い = 無対話で既定
            return new RowStructPickerDialog(registry, options, targetFolder).ShowDialog<bool>(owner);
        }

        private void Populate()
        {
            string filter = (_search.Text ?? string.Empty).Trim();
            var items = new List<object> { NoneLabel };
            foreach (ZnStruct s in _candidates)
            {
                if (filter.Length == 0 || s.Name.Contains(filter, StringComparison.OrdinalIgnoreCase)) { items.Add(s); }
            }
            object? keep = _list.SelectedItem;
            _list.ItemsSource = items;
            _list.SelectedItem = keep != null && items.Contains(keep) ? keep : items[0];
            UpdatePreview();
        }

        private ZnStruct? Selected => _list.SelectedItem as ZnStruct;

        private void UpdatePreview()
        {
            _ok.IsEnabled = _list.SelectedItem != null;
            if (Selected is not { } s)
            {
                _preview.Text = _candidates.Count == 0
                    ? "No reflected structures are available (reflection schema not loaded). The table will own its own columns."
                    : "The table owns its own columns (add them in the editor).";
                return;
            }
            List<DataTableColumn> columns = DataTableRowStructBinding.ColumnsFrom(s, _registry);
            int skipped = s.Fields.Count - columns.Count;
            string list = string.Join(", ", columns.Select(c => $"{c.Name} ({c.Type})"));
            _preview.Text = $"{columns.Count} columns: {list}" + (skipped > 0 ? $"\n({skipped} fields skipped: nested/container types)" : string.Empty);
        }

        private void Accept()
        {
            _options.Columns.Clear();
            if (Selected is { } s)
            {
                _options.RowStruct = s.Name;
                _options.Columns.AddRange(DataTableRowStructBinding.ColumnsFrom(s, _registry));
            }
            else
            {
                _options.RowStruct = string.Empty;
            }
            Close(true);
        }
    }
}
