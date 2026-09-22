using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using ZenEditor.Controls;

namespace ZenEditor.UI
{
    /// <summary>
    /// 「名前を付けて保存」の最小モーダル(コードのみ・XAML なし): アセット名 + 保存先フォルダ(仮想パス)。
    /// OK で (folder, name) を返し、キャンセル/owner 無しで null。名前・フォルダが空の間は OK を無効にする。
    /// 枠・余白・ボタン配置は <see cref="ZenDialogWindow"/>(エディタ共通)。
    /// </summary>
    public sealed class SaveAsDialog : ZenDialogWindow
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

            var nameBox = new TextBox { Text = initialName, Watermark = "Asset name" };
            var folderBox = new TextBox { Text = initialFolder, Watermark = "/Game/..." };

            SetBody(new StackPanel
            {
                Spacing = 8,
                Children =
                {
                    new TextBlock { Text = "Name" },
                    nameBox,
                    new TextBlock { Text = "Folder", Margin = new Thickness(0, 6, 0, 0) },
                    folderBox,
                },
            });

            Button ok = AddButton("Save", ZenDialogButtonKind.Primary,
                () => Close(new Result(folderBox.Text!.Trim(), nameBox.Text!.Trim())));
            AddButton("Cancel", ZenDialogButtonKind.Cancel, () => Close(null));

            void Validate() => ok.IsEnabled =
                !string.IsNullOrWhiteSpace(nameBox.Text) && !string.IsNullOrWhiteSpace(folderBox.Text);
            nameBox.TextChanged += (_, _) => Validate();
            folderBox.TextChanged += (_, _) => Validate();
            Validate();

            Opened += (_, _) =>
            {
                nameBox.Focus();
                nameBox.SelectAll();
            };
        }
    }
}
