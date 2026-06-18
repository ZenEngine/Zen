using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// UI テーマ確認用のウィジェットギャラリー。データバインドは行わず、
    /// ゲームエンジンエディタで使う各種コントロールを並べて見た目を点検するためだけの窓。
    /// </summary>
    public partial class ThemeGalleryWindow : Window
    {
        // 同時に複数開かないための単一インスタンス参照。
        private static ThemeGalleryWindow? _instance;

        public ThemeGalleryWindow()
        {
            InitializeComponent();
        }

        /// <summary>ギャラリー窓を開く（既に開いていれば前面化）。</summary>
        public static void ShowSingleton(Window? owner)
        {
            // メニュー項目クリック直後はメニューが閉じてオーナーが再アクティブ化されるため、
            // その後（次サイクル）に表示・前面化しないと背面に回ってしまう。
            Dispatcher.UIThread.Post(() => ShowSingletonCore(owner), DispatcherPriority.Background);
        }

        private static void ShowSingletonCore(Window? owner)
        {
            if (_instance != null)
            {
                // 最小化されている場合は元に戻してから前面化する。
                if (_instance.WindowState == WindowState.Minimized)
                {
                    _instance.WindowState = WindowState.Normal;
                }
                _instance.Show();
                _instance.Activate();
                return;
            }

            var window = new ThemeGalleryWindow
            {
                // 既定(Manual)だと画面外や背面に出てしまうことがあるため、明示的に中央へ。
                WindowStartupLocation = owner != null
                    ? WindowStartupLocation.CenterOwner
                    : WindowStartupLocation.CenterScreen,
            };
            window.Closed += (_, _) =>
            {
                if (ReferenceEquals(_instance, window))
                {
                    _instance = null;
                }
            };

            // Show が成功してから _instance を確定させる（失敗時に取り残さない）。
            if (owner != null)
            {
                window.Show(owner);
            }
            else
            {
                window.Show();
            }
            _instance = window;
            window.Activate();
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
