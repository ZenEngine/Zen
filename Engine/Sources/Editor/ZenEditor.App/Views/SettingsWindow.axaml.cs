using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.DetailPanel.Views;
using ZenEditor.Reflection.Config;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// 設定編集ウィンドウ。<see cref="ConfigEditSession"/> の StructValue を既存の Details(PropertyGrid)で
    /// 編集し、閉じるときに <see cref="ConfigEditSession.Save"/> で UserEditor.toml へ書き戻す。
    /// </summary>
    public partial class SettingsWindow : Window
    {
        private static SettingsWindow? _instance;
        private ConfigEditSession? _session;

        public SettingsWindow()
        {
            InitializeComponent();
        }

        public static void Open(Window? owner, ConfigEditSession session, IUndoService? undo)
        {
            Dispatcher.UIThread.Post(() => OpenCore(owner, session, undo), DispatcherPriority.Background);
        }

        private static void OpenCore(Window? owner, ConfigEditSession session, IUndoService? undo)
        {
            if (_instance != null)
            {
                if (_instance.WindowState == WindowState.Minimized)
                {
                    _instance.WindowState = WindowState.Normal;
                }
                _instance.Show();
                _instance.Activate();
                return;
            }

            // 空の選択サービスを渡してデモ表示パスを避け、設定ドキュメントを直接流す。
            var vm = new DetailPanelViewModel(undo, session.Schema.Registry, new SelectionService());
            vm.SetObject(session.Schema.Root, session.Values);

            var window = new SettingsWindow
            {
                WindowStartupLocation = owner != null
                    ? WindowStartupLocation.CenterOwner
                    : WindowStartupLocation.CenterScreen,
                _session = session,
            };
            window.FindControl<TextBlock>("Subtitle")!.Text = session.Schema.Section;
            window.FindControl<ContentControl>("DetailHost")!.Content =
                new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = vm };

            window.Closed += (_, _) =>
            {
                session.Save();
                if (ReferenceEquals(_instance, window))
                {
                    _instance = null;
                }
            };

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
