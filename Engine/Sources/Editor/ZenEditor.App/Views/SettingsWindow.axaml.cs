using System;
using System.Collections.Generic;
using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;
using ZenEditor.App.ViewModels;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.Settings;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// 設定編集ウィンドウ。左のページ一覧で選び、右の Details(PropertyGrid)で編集する。
    /// 編集セッション/保存コアレス/最終フラッシュは <see cref="SettingsWindowViewModel"/> 側。
    /// View はウィンドウの単一インスタンス管理と DetailPanel の埋め込みだけを担う。
    /// </summary>
    public partial class SettingsWindow : Window
    {
        private static SettingsWindow? _instance;

        // ページごとの DetailPanel ビュー。切替時に作り直さず使い回す(スクロール位置等を保つ)。
        private readonly List<Control> _pageViews = new();
        private SettingsWindowViewModel? _vm;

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
            window.Attach(new SettingsWindowViewModel(pageTypes, config, undo, clipboard));

            window.Closed += (_, _) =>
            {
                window._vm?.Close(); // 購読解除 + 最終フラッシュ(全ページ)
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

        private void Attach(SettingsWindowViewModel vm)
        {
            _vm = vm;
            DataContext = vm;

            // DetailPanel を code-behind で埋め込む(ページごとに1回だけ生成)。
            foreach (SettingsPageViewModel page in vm.Pages)
            {
                _pageViews.Add(new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = page.Detail });
            }
            vm.PropertyChanged += (_, e) =>
            {
                if (e.PropertyName == nameof(SettingsWindowViewModel.SelectedIndex))
                {
                    UpdateDetailHost();
                }
            };
            UpdateDetailHost();
        }

        private void UpdateDetailHost()
        {
            if (_vm == null)
            {
                return;
            }
            int index = _vm.SelectedIndex;
            ContentControl detailHost = this.FindControl<ContentControl>("DetailHost")!;
            if (index >= 0 && index < _pageViews.Count)
            {
                detailHost.Content = _pageViews[index];
            }
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
