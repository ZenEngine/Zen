using Avalonia.Controls;
using Avalonia.Markup.Xaml;

namespace ZenEditor.SceneOutliner.Views
{
    /// <summary>
    /// アウトライナーの可視トグル(目アイコン)セル。見た目・状態切替は XAML 側で完結する
    /// (チェック状態 = 非表示は ToggleButton 自身が保持)。
    /// </summary>
    public partial class OutlinerVisibilityCell : UserControl
    {
        public OutlinerVisibilityCell()
        {
            InitializeComponent();
        }

        private void InitializeComponent() => AvaloniaXamlLoader.Load(this);
    }
}
