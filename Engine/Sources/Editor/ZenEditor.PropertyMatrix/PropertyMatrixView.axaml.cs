using Avalonia.Controls;
using Avalonia.Input;

namespace ZenEditor.PropertyMatrix
{
    /// <summary>
    /// プロパティマトリクス(EditorTabWindow のタブとして開く)。中身は
    /// <see cref="PropertyMatrixViewModel"/> が持ち、ここはビュー都合(Enter で開く)だけ。
    /// </summary>
    public partial class PropertyMatrixView : UserControl
    {
        public PropertyMatrixView()
        {
            InitializeComponent();
            // Enter = 選択行のアセットを型別エディタで開く(名前セルのダブルクリックと同じ)。
            // セル内の編集子(TextBox 等)がフォーカスを持つときは編集確定に譲る。
            Grid.KeyDown += (_, e) =>
            {
                if (e.Key == Key.Enter && e.KeyModifiers == KeyModifiers.None
                    && e.Source is not TextBox && DataContext is PropertyMatrixViewModel vm
                    && vm.OpenSelectedCommand.CanExecute(null))
                {
                    vm.OpenSelectedCommand.Execute(null);
                    e.Handled = true;
                }
            };
        }
    }
}
