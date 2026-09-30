using System;
using System.Collections.Generic;
using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;
using ZenEditor.App.ViewModels;
using ZenEditor.Controls;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.UI;
using ZenEditor.Settings;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// 設定編集タブ。左のページ一覧で選び、右の Details(PropertyGrid)で編集する。
    /// 編集セッション/保存コアレス/最終フラッシュは <see cref="SettingsWindowViewModel"/> 側
    /// (タブクローズで OnTabClosed → Close)。View は DetailPanel の埋め込みだけを担う。
    /// 二重オープンはタブの重複判定キーで防ぐ(既存があれば前面化)。
    /// </summary>
    public partial class SettingsView : UserControl
    {
        /// <summary>置き場ごとに 1 つ(Editor Preferences と Project Settings は別のウィンドウ)。</summary>
        private static string TabDedupeKeyOf(ZenEditor.Settings.SettingsScope scope) => "Settings." + scope;

        internal static string TitleOf(ZenEditor.Settings.SettingsScope scope) =>
            scope == ZenEditor.Settings.SettingsScope.Project ? "Project Settings" : "Editor Preferences";

        // 開いている窓の VM(置き場ごと)。既に開いている窓へ「このページを選んで」を届けるため(閉じたら捨てる)。
        private static readonly Dictionary<ZenEditor.Settings.SettingsScope, SettingsWindowViewModel> s_open = new();

        // ページごとの DetailPanel ビュー。切替時に作り直さず使い回す(スクロール位置等を保つ)。
        private readonly List<Control> _pageViews = new();
        private SettingsWindowViewModel? _vm;

        public SettingsView()
        {
            InitializeComponent();
        }

        /// <param name="restartRuntime">
        /// ランタイム(ビューポート)の再起動。<c>[RequiresRestart]</c> の設定を変えたときに出るバーのボタンが呼ぶ。
        /// null = ボタンを出さない(案内だけ)。
        /// </param>
        /// <param name="restartEditor">
        /// エディタ本体の再起動(<c>RestartScope.RuntimeAndEditor</c> の設定用)。null = ボタンを出さない。
        /// </param>
        public static void Open(ZenEditor.Settings.SettingsScope scope, IReadOnlyList<Type> pageTypes, IConfigService config,
            IUndoRedo? undo, IClipboardService? clipboard, ZenEditor.DetailPanel.IPropertyEditorRegistry editors,
            Action? restartRuntime = null, Action? restartEditor = null, ZenEditor.Reflection.TypeRegistry? typeReferences = null,
            Type? select = null)
        {
            string tabDedupeKey = TabDedupeKeyOf(scope);
            // メニュー項目クリック直後はメニューが閉じて元の窓が再アクティブ化されるため、
            // 次サイクルで開かないと背面に回ってしまう。
            Dispatcher.UIThread.Post(() =>
            {
                if (EditorTabWindow.TryActivateExisting(tabDedupeKey))
                {
                    // 既に開いている: 前に出したうえで、頼まれたページへ切り替える。
                    if (select != null && s_open.TryGetValue(scope, out SettingsWindowViewModel? open) && !open.IsClosed)
                    {
                        open.SelectPage(select);
                    }
                    return;
                }
                var view = new SettingsView();
                var vm = new SettingsWindowViewModel(
                    pageTypes, config, undo, clipboard, editors, restartRuntime, restartEditor, typeReferences, TitleOf(scope), select);
                s_open[scope] = vm;
                // 閉じたら覚えておくのをやめる(閉じた VM / View / 編集セッションを静的な表から離す)。自分が覚えられているときだけ消す。
                vm.Closed += () =>
                {
                    if (s_open.TryGetValue(scope, out SettingsWindowViewModel? current) && ReferenceEquals(current, vm))
                    {
                        s_open.Remove(scope);
                    }
                };
                view.Attach(vm);
                EditorTabWindow.Open(view, vm, tabDedupeKey);
            }, DispatcherPriority.Background);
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
