using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using ZenEditor.App.ViewModels;
using ZenEditor.Controls;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// ビューポートパネル。表示ロジック(表示モード・プレースホルダ)はすべて
    /// <see cref="ViewportViewModel"/> にあり、コードビハインドは
    /// 「View が所有するネイティブ埋め込みホストを VM へ引き渡す」配線だけを行う。
    /// </summary>
    public partial class ViewportView : UserControl
    {
        public ViewportView()
        {
            InitializeComponent();
            DataContextChanged += (_, _) =>
            {
                if (DataContext is ViewportViewModel vm)
                {
                    vm.AttachHost(this.FindControl<NativeAppHost>("Host")!);
                }
            };
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
