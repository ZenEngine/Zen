using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using ZenEditor.Controls;
using ZenEditor.Reflection;
using ZenEditor.ScriptData;

namespace ZenEditor.ScriptDataEditor.Views
{
    /// <summary>
    /// "New > Script Data" の型の選択画面。上 = 検索、中 = 候補(作れる ScriptData のクラス。作成メニューのあるものが先)、
    /// 下 = 選んだクラスのフィールド。OK で <see cref="ScriptDataCreateOptions"/> を埋めて true、キャンセルは false。
    /// </summary>
    internal sealed class ScriptDataTypePickerDialog : ZenDialogWindow
    {
        private readonly TypeRegistry? _registry;
        private readonly ScriptDataCreateOptions _options;
        private readonly IReadOnlyList<ZnClass> _candidates;
        private readonly TextBox _search;
        private readonly ListBox _list;
        private readonly TextBlock _preview;
        private readonly Button _ok;

        private ScriptDataTypePickerDialog(TypeRegistry? registry, ScriptDataCreateOptions options, string targetFolder)
        {
            _registry = registry;
            _options = options;
            _candidates = registry != null ? ScriptDataTypes.Candidates(registry) : Array.Empty<ZnClass>();

            Title = "Pick Script Data Class";
            SizeToContent = SizeToContent.Manual;
            CanResize = true;
            Width = 480;
            Height = 520;
            MinWidth = 360;
            MinHeight = 320;

            _search = new TextBox { Watermark = "Search classes" };
            ZenEditor.UI.SearchBox.SetIsClearable(_search, true);
            _search.TextChanged += (_, _) => Populate();
            _list = new ListBox();
            _list.ItemTemplate = new Avalonia.Controls.Templates.FuncDataTemplate<ZnClass>((cls, _) =>
                new TextBlock { Text = cls == null ? string.Empty : cls.CreateMenu ?? cls.Name });
            _list.SelectionChanged += (_, _) => UpdatePreview();
            _list.DoubleTapped += (_, _) => { if (_ok?.IsEnabled == true) { Accept(); } };
            _preview = new TextBlock { Opacity = 0.8, TextWrapping = Avalonia.Media.TextWrapping.Wrap };
            _ok = new Button { Content = "Create" };
            _ok.Click += (_, _) => Accept();

            var root = new Grid { RowDefinitions = new RowDefinitions("Auto,Auto,*,Auto") };
            var header = new TextBlock
            {
                Text = $"Class of the new Script Data in {targetFolder}",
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
            root.Children.Add(header);
            root.Children.Add(_search);
            root.Children.Add(_list);
            root.Children.Add(previewBorder);
            SetBody(root);

            AddButton(_ok, ZenDialogButtonKind.Primary);
            AddButton("Cancel", ZenDialogButtonKind.Cancel, () => Close(false));

            Populate();
            Opened += (_, _) => _search.Focus();
        }

        public static Task<bool> ShowAsync(Window? owner, TypeRegistry? registry, ScriptDataCreateOptions options, string targetFolder)
        {
            if (owner == null)
            {
                // 窓が無い = 無対話(オプションの型名をそのまま使う)。
                return Task.FromResult(!string.IsNullOrEmpty(options.TypeName));
            }
            return new ScriptDataTypePickerDialog(registry, options, targetFolder).ShowDialog<bool>(owner);
        }

        private void Populate()
        {
            string filter = (_search.Text ?? string.Empty).Trim();
            List<ZnClass> items = _candidates
                .Where(c => filter.Length == 0 || c.Name.Contains(filter, StringComparison.OrdinalIgnoreCase)
                    || (c.CreateMenu?.Contains(filter, StringComparison.OrdinalIgnoreCase) ?? false))
                .ToList();
            object? keep = _list.SelectedItem;
            _list.ItemsSource = items;
            _list.SelectedItem = keep is ZnClass kept && items.Contains(kept) ? kept : items.FirstOrDefault();
            UpdatePreview();
        }

        private ZnClass? Selected => _list.SelectedItem as ZnClass;

        private void UpdatePreview()
        {
            _ok.IsEnabled = Selected != null;
            if (Selected is not { } cls)
            {
                _preview.Text = _candidates.Count == 0
                    ? "No Script Data classes are available (the runtime has not loaded the game scripts yet)."
                    : "Select a class.";
                return;
            }
            IReadOnlyList<Property> fields = _registry?.GetAllFields(cls) ?? (IReadOnlyList<Property>)Array.Empty<Property>();
            _preview.Text = $"{cls.Name}\n{fields.Count} fields: {string.Join(", ", fields.Select(static f => f.Name))}";
        }

        private void Accept()
        {
            if (Selected is not { } cls)
            {
                return;
            }
            _options.TypeName = cls.Name;
            Close(true);
        }
    }
}
