using System.Threading.Tasks;
using Avalonia.Controls;
using ZenEditor.Controls;

namespace ZenEditor.ScriptingEditor
{
    /// <summary>
    /// C# スクリプト名の入力ダイアログ(コードのみの最小モーダル)。OK でクラス名(トリム済み)、
    /// キャンセルで null を返す。識別子としての妥当性チェックは呼び出し側(ScriptingContribution)。
    /// 枠・余白・ボタン配置は <see cref="ZenDialogWindow"/>(エディタ共通)。
    /// </summary>
    internal sealed class ScriptNameDialog : ZenDialogWindow
    {
        private readonly TextBox _nameBox;

        private ScriptNameDialog()
        {
            Title = "New C# Script";
            Width = 380;
            SizeToContent = SizeToContent.Height;

            _nameBox = new TextBox { Watermark = "MyScript", Text = "NewScript" };
            SetBody(new StackPanel
            {
                Spacing = 12,
                Children =
                {
                    new TextBlock { Text = "スクリプトのクラス名(namespace は Game 固定):" },
                    _nameBox,
                },
            });

            AddButton("Create", ZenDialogButtonKind.Primary, () => Close(_nameBox.Text?.Trim()));
            AddButton("Cancel", ZenDialogButtonKind.Cancel, () => Close(null));

            Opened += (_, _) => { _nameBox.Focus(); _nameBox.SelectAll(); };
        }

        public static Task<string?> ShowAsync(Window owner) => new ScriptNameDialog().ShowDialog<string?>(owner);
    }
}
