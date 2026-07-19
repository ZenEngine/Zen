using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;

namespace ZenEditor.ScriptingEditor
{
    /// <summary>
    /// C# スクリプト名の入力ダイアログ(コードのみの最小モーダル)。OK でクラス名(トリム済み)、
    /// キャンセルで null を返す。識別子としての妥当性チェックは呼び出し側(ScriptingContribution)。
    /// </summary>
    internal sealed class ScriptNameDialog : Window
    {
        private readonly TextBox _nameBox;

        private ScriptNameDialog()
        {
            Title = "New C# Script";
            Width = 380;
            SizeToContent = SizeToContent.Height;
            CanResize = false;
            WindowStartupLocation = WindowStartupLocation.CenterOwner;

            _nameBox = new TextBox { Watermark = "MyScript", Text = "NewScript" };

            var ok = new Button { Content = "Create", IsDefault = true, MinWidth = 80 };
            ok.Click += (_, _) => Close(_nameBox.Text?.Trim());
            var cancel = new Button { Content = "Cancel", IsCancel = true, MinWidth = 80 };
            cancel.Click += (_, _) => Close(null);

            Content = new StackPanel
            {
                Margin = new Thickness(16),
                Spacing = 12,
                Children =
                {
                    new TextBlock { Text = "スクリプトのクラス名(namespace は Game 固定):" },
                    _nameBox,
                    new StackPanel
                    {
                        Orientation = Orientation.Horizontal,
                        HorizontalAlignment = HorizontalAlignment.Right,
                        Spacing = 8,
                        Children = { ok, cancel },
                    },
                },
            };

            Opened += (_, _) => { _nameBox.Focus(); _nameBox.SelectAll(); };
        }

        public static Task<string?> ShowAsync(Window owner) => new ScriptNameDialog().ShowDialog<string?>(owner);
    }
}
