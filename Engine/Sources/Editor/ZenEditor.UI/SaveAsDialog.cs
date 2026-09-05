using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;

namespace ZenEditor.UI
{
    /// <summary>
    /// 「名前を付けて保存」の最小モーダル(コードのみ・XAML なし): アセット名 + 保存先フォルダ(仮想パス)。
    /// OK で (folder, name) を返し、キャンセル/owner 無しで null。名前・フォルダが空の間は OK を無効にする。
    /// </summary>
    public sealed class SaveAsDialog : Window
    {
        public readonly record struct Result(string FolderVirtual, string BaseName);

        public static Task<Result?> ShowAsync(Window? owner, string title, string initialName, string initialFolder)
        {
            if (owner == null)
            {
                return Task.FromResult<Result?>(null);
            }
            return new SaveAsDialog(title, initialName, initialFolder).ShowDialog<Result?>(owner);
        }

        private SaveAsDialog(string title, string initialName, string initialFolder)
        {
            Title = title;
            Width = 480;
            SizeToContent = SizeToContent.Height;
            CanResize = false;
            WindowStartupLocation = WindowStartupLocation.CenterOwner;

            var nameBox = new TextBox { Text = initialName, Watermark = "Asset name" };
            var folderBox = new TextBox { Text = initialFolder, Watermark = "/Game/..." };
            var ok = new Button { Content = "Save", IsDefault = true, MinWidth = 90 };
            var cancel = new Button { Content = "Cancel", IsCancel = true, MinWidth = 90 };

            void Validate() => ok.IsEnabled =
                !string.IsNullOrWhiteSpace(nameBox.Text) && !string.IsNullOrWhiteSpace(folderBox.Text);
            nameBox.TextChanged += (_, _) => Validate();
            folderBox.TextChanged += (_, _) => Validate();
            Validate();

            ok.Click += (_, _) => Close(new Result(folderBox.Text!.Trim(), nameBox.Text!.Trim()));
            cancel.Click += (_, _) => Close(null);

            Content = new StackPanel
            {
                Margin = new Thickness(16),
                Spacing = 8,
                Children =
                {
                    new TextBlock { Text = "Name" },
                    nameBox,
                    new TextBlock { Text = "Folder", Margin = new Thickness(0, 6, 0, 0) },
                    folderBox,
                    new StackPanel
                    {
                        Orientation = Orientation.Horizontal,
                        HorizontalAlignment = HorizontalAlignment.Right,
                        Spacing = 8,
                        Margin = new Thickness(0, 8, 0, 0),
                        Children = { ok, cancel },
                    },
                },
            };

            Opened += (_, _) =>
            {
                nameBox.Focus();
                nameBox.SelectAll();
            };
        }
    }
}
