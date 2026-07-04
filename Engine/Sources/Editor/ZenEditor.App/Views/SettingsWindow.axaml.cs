using System;
using System.Collections.Generic;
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
    /// 設定編集ウィンドウ。左のページ一覧(<see cref="ISettingsUIProvider"/> 実装ごと)で選び、右の Details
    /// (PropertyGrid)で <see cref="ConfigEditSession"/> を write-through 編集する。observable なら編集が即
    /// INPC を発火するので、変更を **コアレスして1回**だけ保存する(通知地獄を避ける)。閉じる時に全ページ最終フラッシュ。
    /// </summary>
    public partial class SettingsWindow : Window
    {
        private static SettingsWindow? _instance;

        private readonly List<ConfigEditSession> _sessions = new();
        private readonly List<Action> _detach = new();

        public SettingsWindow()
        {
            InitializeComponent();
        }

        public static void Open(Window? owner, IReadOnlyList<Type> pageTypes, IConfigService config,
            IUndoService? undo, IClipboardService? clipboard)
        {
            Dispatcher.UIThread.Post(() => OpenCore(owner, pageTypes, config, undo, clipboard), DispatcherPriority.Background);
        }

        private static void OpenCore(Window? owner, IReadOnlyList<Type> pageTypes, IConfigService config,
            IUndoService? undo, IClipboardService? clipboard)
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

            var window = new SettingsWindow
            {
                WindowStartupLocation = owner != null
                    ? WindowStartupLocation.CenterOwner
                    : WindowStartupLocation.CenterScreen,
            };

            var titles = new List<string>();
            var views = new List<Control>();
            foreach (Type type in pageTypes)
            {
                // ページごとに独立した編集セッション(write-through)を作る。
                ConfigEditSession session = config.Open(type);

                // 空の選択サービスを渡してデモ表示パスを避け、設定インスタンスを直接編集する。
                // VM は session 固有の registry と隔離した選択を持つ別インスタンス(共有 singleton ではない)。
                var vm = new DetailPanelViewModel(undo, session.Schema.Registry, new SelectionService(), clipboard);
                vm.SetObject(session.Schema.Root, session.Target);

                titles.Add((session.Instance as ISettingsUIProvider)?.SettingsTitle ?? session.Schema.Section);
                views.Add(new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = vm });
                window._sessions.Add(session);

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
                    window._detach.Add(() => inpc.PropertyChanged -= OnSettingChanged);
                }
            }

            ListBox pageList = window.FindControl<ListBox>("PageList")!;
            ContentControl detailHost = window.FindControl<ContentControl>("DetailHost")!;
            TextBlock subtitle = window.FindControl<TextBlock>("Subtitle")!;
            pageList.ItemsSource = titles;
            pageList.SelectionChanged += (_, _) =>
            {
                int index = pageList.SelectedIndex;
                if (index >= 0 && index < views.Count)
                {
                    detailHost.Content = views[index];
                    subtitle.Text = window._sessions[index].Schema.Section;
                }
            };
            pageList.SelectedIndex = 0;

            window.Closed += (_, _) =>
            {
                foreach (Action detach in window._detach)
                {
                    detach();
                }
                foreach (ConfigEditSession session in window._sessions)
                {
                    session.Save(); // 最終フラッシュ(全ページ)
                }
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
