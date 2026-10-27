using System.Collections.Generic;
using System.Windows;
using System.Windows.Controls;
using Microsoft.VisualStudio.PlatformUI;
using Microsoft.VisualStudio.Shell;

namespace Zen.VisualStudio
{
    /// <summary>複数の Zen ランタイムから 1 つ選ぶダイアログ(VS のテーマに乗る DialogWindow)。XAML を持たずコードで組む。</summary>
    internal sealed class RuntimePickerWindow : DialogWindow
    {
        private readonly ListBox _list;
        private ZenRuntime? _selected;

        private RuntimePickerWindow(IReadOnlyList<ZenRuntime> runtimes, HashSet<int> debugged)
        {
            Title = "Attach to Zen";
            Width = 560;
            SizeToContent = SizeToContent.Height;
            ResizeMode = ResizeMode.NoResize;
            WindowStartupLocation = WindowStartupLocation.CenterOwner;
            HasMaximizeButton = false;
            HasMinimizeButton = false;

            var root = new Grid { Margin = new Thickness(12) };
            root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

            var caption = new TextBlock
            {
                Text = "Select the Zen runtime to attach the .NET debugger to:",
                Margin = new Thickness(0, 0, 0, 8),
            };
            Grid.SetRow(caption, 0);
            root.Children.Add(caption);

            _list = new ListBox { MinHeight = 80, MaxHeight = 300 };
            foreach (ZenRuntime runtime in runtimes)
            {
                bool attached = debugged.Contains(runtime.ProcessId);
                _list.Items.Add(new ListBoxItem
                {
                    Content = runtime.Describe() + (attached ? "  (already attached)" : ""),
                    Tag = runtime,
                    IsEnabled = !attached,
                });
            }
            foreach (ListBoxItem item in _list.Items)
            {
                if (item.IsEnabled)
                {
                    _list.SelectedItem = item;
                    break;
                }
            }
            _list.MouseDoubleClick += (sender, args) => Accept();
            Grid.SetRow(_list, 1);
            root.Children.Add(_list);

            var buttons = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                HorizontalAlignment = HorizontalAlignment.Right,
                Margin = new Thickness(0, 12, 0, 0),
            };
            var attach = new Button { Content = "Attach", MinWidth = 80, Margin = new Thickness(0, 0, 8, 0), IsDefault = true };
            attach.Click += (sender, args) => Accept();
            var cancel = new Button { Content = "Cancel", MinWidth = 80, IsCancel = true };
            buttons.Children.Add(attach);
            buttons.Children.Add(cancel);
            Grid.SetRow(buttons, 2);
            root.Children.Add(buttons);

            Content = root;
        }

        private void Accept()
        {
            if (_list.SelectedItem is ListBoxItem { IsEnabled: true, Tag: ZenRuntime runtime })
            {
                _selected = runtime;
                DialogResult = true;
            }
        }

        /// <summary>選ばれたランタイム。キャンセルは null。</summary>
        public static ZenRuntime? Show(IReadOnlyList<ZenRuntime> runtimes, HashSet<int> debugged)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            var window = new RuntimePickerWindow(runtimes, debugged);
            return window.ShowModal() == true ? window._selected : null;
        }
    }
}
