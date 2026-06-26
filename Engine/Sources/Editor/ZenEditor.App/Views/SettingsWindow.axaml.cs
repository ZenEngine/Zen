using System.ComponentModel;
using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.DetailPanel.Views;
using ZenEditor.Extensibility;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// 設定編集ウィンドウ。<see cref="ConfigEditSession"/> の対象を Details(PropertyGrid)で write-through
    /// 編集する。observable なら編集が即 INPC を発火するので、変更を **コアレスして1回**だけ保存する
    /// (一括編集でも保存は tick あたり1回=通知地獄を避ける)。閉じる時に最終フラッシュ。
    /// </summary>
    public partial class SettingsWindow : Window
    {
        private static SettingsWindow? _instance;
        private ConfigEditSession? _session;

        public SettingsWindow()
        {
            InitializeComponent();
        }

        public static void Open(Window? owner, ConfigEditSession session, IUndoService? undo, IClipboardService? clipboard)
        {
            Dispatcher.UIThread.Post(() => OpenCore(owner, session, undo, clipboard), DispatcherPriority.Background);
        }

        private static void OpenCore(Window? owner, ConfigEditSession session, IUndoService? undo, IClipboardService? clipboard)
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

            // 空の選択サービスを渡してデモ表示パスを避け、設定インスタンスを write-through 編集する。
            // VM は session 固有の registry と隔離した選択を持つ別インスタンス(共有 singleton ではない)。
            // クリップボードは DI 登録済みの中立サービスをそのまま使う(OS グローバルなので窓非依存)。
            var vm = new DetailPanelViewModel(undo, session.Schema.Registry, new SelectionService(), clipboard);
            vm.SetObject(session.Schema.Root, session.Target);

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

            // 変更をコアレスして保存(observable な設定のみ。複数発火を tick で1回に畳む)。
            bool savePending = false;
            void OnSettingChanged(object? _, PropertyChangedEventArgs __)
            {
                if (savePending)
                {
                    return;
                }
                savePending = true;
                Dispatcher.UIThread.Post(() => { savePending = false; session.Save(); }, DispatcherPriority.Background);
            }
            if (session.Instance is INotifyPropertyChanged inpc)
            {
                inpc.PropertyChanged += OnSettingChanged;
            }

            window.Closed += (_, _) =>
            {
                if (session.Instance is INotifyPropertyChanged i)
                {
                    i.PropertyChanged -= OnSettingChanged;
                }
                session.Save(); // 最終フラッシュ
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
