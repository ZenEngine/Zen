using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;
using ZenEditor.App.ViewModels;
using ZenEditor.Core;
using ZenEditor.UI;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// Help &gt; About Zen Editor の中身。内容は <see cref="AboutViewModel"/>(バージョン情報 + プロジェクト)。
    /// 出し方はモーダル(所有窓を触れなくする)= 二重オープンも起きない。閉じる経路は Close ボタン /
    /// Esc / 窓の × の三つで、いずれも <see cref="AboutViewModel.CloseTab"/> 経由の窓 Close に集約する。
    /// </summary>
    public partial class AboutView : UserControl
    {
        public AboutView()
        {
            InitializeComponent();
        }

        public static void Open(ZenProject project, IClipboardService? clipboard)
        {
            // メニュー項目クリック直後はメニューが閉じて元の窓が再アクティブ化されるため、
            // 次サイクルで開かないと背面に回ってしまう。
            Dispatcher.UIThread.Post(() =>
            {
                Window? owner =
                    (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
                if (owner == null)
                {
                    return; // ヘッドレス等、所有窓が無いときはモーダルを出せない
                }
                var vm = new AboutViewModel(project, clipboard);
                var window = new Window
                {
                    Title = vm.TabTitle,
                    Content = new AboutView { DataContext = vm },
                    DataContext = vm,
                    SizeToContent = SizeToContent.WidthAndHeight, // 幅は中身(AboutView.Width=560)が決める
                    CanResize = false,
                    ShowInTaskbar = false,
                    WindowStartupLocation = WindowStartupLocation.CenterOwner,
                };
                vm.CloseTab = window.Close; // Close ボタン(CloseCommand)の行き先
                window.KeyDown += (_, e) =>
                {
                    if (e.Key == Avalonia.Input.Key.Escape)
                    {
                        window.Close();
                    }
                };
                _ = window.ShowDialog(owner);
            }, DispatcherPriority.Background);
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
