using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;
using ZenEditor.App.ViewModels;
using ZenEditor.Core;
using ZenEditor.UI;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// Help &gt; About Zen Editor のタブ。内容は <see cref="AboutViewModel"/>(バージョン情報 + プロジェクト)。
    /// 二重オープンはタブの重複判定キーで防ぐ(既存があれば前面化)。SettingsView と同じ開き方。
    /// </summary>
    public partial class AboutView : UserControl
    {
        private const string TabDedupeKey = "About";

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
                if (EditorTabWindow.TryActivateExisting(TabDedupeKey))
                {
                    return;
                }
                var vm = new AboutViewModel(project, clipboard);
                var view = new AboutView { DataContext = vm };
                EditorTabWindow.Open(view, vm, TabDedupeKey);
            }, DispatcherPriority.Background);
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
