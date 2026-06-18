using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Markup.Xaml;
using ZenEditor.ContentsBrowser.ViewModels;

namespace ZenEditor.ContentsBrowser.Views
{
    public partial class ContentBrowser : UserControl
    {
        public ContentBrowser()
        {
            InitializeComponent();
        }

        /// <summary>マウスの戻る/進むボタンで履歴ナビゲーションする（エクスプローラ風）。</summary>
        private void OnPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            if (DataContext is not ContentBrowserViewModel vm)
            {
                return;
            }

            PointerUpdateKind kind = e.GetCurrentPoint(this).Properties.PointerUpdateKind;
            if (kind == PointerUpdateKind.XButton1Pressed)
            {
                if (vm.GoBackCommand.CanExecute(null))
                {
                    vm.GoBackCommand.Execute(null);
                }
                e.Handled = true;
            }
            else if (kind == PointerUpdateKind.XButton2Pressed)
            {
                if (vm.GoForwardCommand.CanExecute(null))
                {
                    vm.GoForwardCommand.Execute(null);
                }
                e.Handled = true;
            }
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
