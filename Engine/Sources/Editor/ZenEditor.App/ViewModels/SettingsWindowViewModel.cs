using System;
using System.Collections.Generic;
using System.ComponentModel;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.UI;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;

namespace ZenEditor.App.ViewModels
{
    /// <summary>設定ウィンドウの1ページ(=<see cref="ISettingsUIProvider"/> 実装1つ)。</summary>
    public sealed class SettingsPageViewModel
    {
        public SettingsPageViewModel(string title, string section, DetailPanelViewModel detail)
        {
            Title = title;
            Section = section;
            Detail = detail;
        }

        /// <summary>左ナビに出すページ名。</summary>
        public string Title { get; }

        /// <summary>サブタイトルに出すセクション名(TOML のセクション)。</summary>
        public string Section { get; }

        /// <summary>右の Details(PropertyGrid)用 VM。</summary>
        public DetailPanelViewModel Detail { get; }
    }

    /// <summary>
    /// 設定編集ウィンドウの VM。ページ一覧(<see cref="ISettingsUIProvider"/> 実装ごと)と選択状態を持ち、
    /// 各ページの <see cref="ConfigEditSession"/> を write-through 編集する。observable なら編集が即
    /// INPC を発火するので、変更を **コアレスして1回**だけ保存する(通知地獄を避ける)。閉じる時に全ページ最終フラッシュ。
    /// </summary>
    public partial class SettingsWindowViewModel : ObservableObject, ZenEditor.UI.IEditorTabDocument
    {
        private readonly List<ConfigEditSession> _sessions = new();
        private readonly List<Action> _detach = new();

        // ===== タブ契約(IEditorTabDocument)。クローズで最終フラッシュ =====
        public string TabTitle => "Editor Settings";
        void ZenEditor.UI.IEditorTabDocument.OnTabClosed() => Close();

        public IReadOnlyList<SettingsPageViewModel> Pages { get; }

        /// <summary>選択中ページ(左ナビ)。切替でサブタイトルが追従する。</summary>
        [ObservableProperty] public partial int SelectedIndex { get; set; } = -1;

        /// <summary>ヘッダのサブタイトル(選択ページのセクション名)。</summary>
        [ObservableProperty] public partial string Subtitle { get; set; } = string.Empty;

        public SettingsWindowViewModel(IReadOnlyList<Type> pageTypes, IConfigService config,
            IUndoRedo? undo, IClipboardService? clipboard, IPropertyEditorRegistry editors)
        {
            var pages = new List<SettingsPageViewModel>();
            foreach (Type type in pageTypes)
            {
                // ページごとに独立した編集セッション(write-through)を作る。
                ConfigEditSession session = config.Open(type);

                // 空の選択サービスを渡してデモ表示パスを避け、設定インスタンスを直接編集する。
                // VM は session 固有の registry と隔離した選択を持つ別インスタンス(共有 singleton ではない)。
                // 共有の編集子レジストリ(アセットピッカー等)を必ず渡す。省略すると DetailPanelViewModel が
                // 空のレジストリを黙って使い、型付き参照等が素の編集子へ落ちる(設定画面だけ見た目が違う事故)。
                var vm = new DetailPanelViewModel(undo, session.Schema.Registry, new SelectionService(), clipboard,
                    editors: editors);
                vm.SetObject(session.Schema.Root, session.Target);

                string title = (session.Instance as ISettingsUIProvider)?.SettingsTitle ?? session.Schema.Section;
                pages.Add(new SettingsPageViewModel(title, session.Schema.Section, vm));
                _sessions.Add(session);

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
                    _detach.Add(() => inpc.PropertyChanged -= OnSettingChanged);
                }
            }
            Pages = pages;
            if (pages.Count > 0)
            {
                SelectedIndex = 0;
            }
        }

        partial void OnSelectedIndexChanged(int value)
        {
            if (value >= 0 && value < Pages.Count)
            {
                Subtitle = Pages[value].Section;
            }
        }

        /// <summary>ウィンドウを閉じるときに呼ぶ: INPC 購読を解除し、全ページを最終フラッシュする。</summary>
        public void Close()
        {
            foreach (Action detach in _detach)
            {
                detach();
            }
            _detach.Clear();
            foreach (ConfigEditSession session in _sessions)
            {
                session.Save(); // 最終フラッシュ(全ページ)
            }
        }
    }
}
