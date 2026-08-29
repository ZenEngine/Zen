using System.Linq;
using Avalonia.Controls;
using Avalonia.Styling;

namespace ZenEditor.App.Views
{
    /// <summary>表示モードのネスト式ドロップダウン(DataContext = ViewModeMenuViewModel)。</summary>
    public partial class ViewModeDropDown : UserControl
    {
        public ViewModeDropDown()
        {
            InitializeComponent();
            // ネスト: グループ MenuItem が生成する子コンテナにも同じテーマを使わせる(自己参照)。
            // XAML の DynamicResource はリソース探索(ポップアップ→配置先の木)に依存して解決されない
            // ことがあるため、テーマ自身をオブジェクト参照で Setter に足す(探索不要・木の形に非依存)。
            if (Resources["ViewModeMenuItemTheme"] is ControlTheme theme
                && !theme.Setters.OfType<Setter>().Any(s => s.Property == ItemsControl.ItemContainerThemeProperty))
            {
                theme.Setters.Add(new Setter(ItemsControl.ItemContainerThemeProperty, theme));
            }
        }
    }
}
