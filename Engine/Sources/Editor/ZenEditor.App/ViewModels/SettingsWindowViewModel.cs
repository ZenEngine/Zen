using System;
using System.Collections.Generic;
using System.ComponentModel;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.UI;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;

namespace ZenEditor.App.ViewModels
{
    /// <summary>設定ウィンドウの1ページ(=<see cref="ISettingsUIProvider"/> 実装1つ)。</summary>
    public sealed class SettingsPageViewModel
    {
        public SettingsPageViewModel(string title, string section, DetailPanelViewModel detail,
            Type? settingsType = null, string? file = null)
        {
            Title = title;
            Section = section;
            Detail = detail;
            SettingsType = settingsType;
            File = file ?? string.Empty;
        }

        /// <summary>このページの設定クラス(ページを選んで開くときの鍵)。</summary>
        public Type? SettingsType { get; }

        /// <summary>保存先のファイル(ヘッダのサブタイトルに出す)。</summary>
        public string File { get; }

        /// <summary>左ナビで、このページの上に出す見出し(使い道のまとまりの先頭のページだけ。空 = 出さない)。</summary>
        public string GroupHeader { get; internal set; } = string.Empty;

        public bool HasGroupHeader => GroupHeader.Length > 0;

        /// <summary>ヘッダのサブタイトル(セクション + 保存先)。</summary>
        public string Subtitle => File.Length > 0 ? $"{Section} — {File}" : Section;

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

        /// <summary>ランタイム(ビューポート)の再起動。null = 再起動の導線を持たないホスト(テスト等)。</summary>
        private readonly Action? _restartRuntime;

        /// <summary>エディタ本体の再起動(未保存の確認を通ってから上がり直す)。null = ボタンを出さない。</summary>
        private readonly Action? _restartEditor;

        // ===== タブ契約(IEditorTabDocument)。クローズで最終フラッシュ =====
        public string TabTitle => WindowTitle;

        /// <summary>ウィンドウの見出し(「Editor Preferences」/「Project Settings」)。</summary>
        public string WindowTitle { get; }
        void ZenEditor.UI.IEditorTabDocument.OnTabClosed() => Close();

        public IReadOnlyList<SettingsPageViewModel> Pages { get; }

        /// <summary>選択中ページ(左ナビ)。切替でサブタイトルが追従する。</summary>
        [ObservableProperty] public partial int SelectedIndex { get; set; } = -1;

        /// <summary>ヘッダのサブタイトル(選択ページのセクション名)。</summary>
        [ObservableProperty] public partial string Subtitle { get; set; } = string.Empty;

        /// <summary>
        /// 変更された設定のうち <c>[RequiresRestart]</c> が付いていたものがあるか(バーの表示条件)。
        /// 保存はどの設定も即座に行われるが、**反映**は起動時に読み直されるまで起きない。
        /// </summary>
        [ObservableProperty] public partial bool NeedsRuntimeRestart { get; private set; }

        /// <summary>エディタごと上げ直さないと反映されない変更があったか(ボタンは出さない: 未保存の作業を奪わない)。</summary>
        [ObservableProperty] public partial bool NeedsEditorRestart { get; private set; }

        /// <summary>バーの文言(どちらの範囲が必要かで変わる)。</summary>
        public string RestartNotice => NeedsEditorRestart
            ? "変更した設定の一部は、エディタを再起動すると有効になります。"
            : "変更した設定の一部は、ランタイム(ビューポート)を再起動すると有効になります。";

        public bool HasRestartNotice => NeedsRuntimeRestart || NeedsEditorRestart;

        /// <summary>
        /// ランタイムだけの再起動で足りるとき(= ボタンを出す条件)。エディタごと必要な変更が混ざっているなら、
        /// ランタイムだけ再起動しても直らないのでボタンは出さない(押して「直らない」を体験させない)。
        /// </summary>
        public bool CanRestartRuntime => NeedsRuntimeRestart && !NeedsEditorRestart && _restartRuntime != null;

        /// <summary>エディタごと上げ直す導線を出すか。</summary>
        public bool CanRestartEditor => NeedsEditorRestart && _restartEditor != null;

        partial void OnNeedsRuntimeRestartChanged(bool value) => RaiseRestartNoticeChanged();

        partial void OnNeedsEditorRestartChanged(bool value) => RaiseRestartNoticeChanged();

        private void RaiseRestartNoticeChanged()
        {
            OnPropertyChanged(nameof(RestartNotice));
            OnPropertyChanged(nameof(HasRestartNotice));
            OnPropertyChanged(nameof(CanRestartRuntime));
            OnPropertyChanged(nameof(CanRestartEditor));
        }

        /// <summary>
        /// ランタイムを再起動して、変更した起動時設定を反映する。押した時点で編集中の値を確定
        /// (保存はコアレスされているので、再起動が先に走ると古い値で上がる)。
        /// </summary>
        [RelayCommand]
        private void RestartRuntime()
        {
            if (_restartRuntime == null)
            {
                return;
            }
            foreach (ConfigEditSession session in _sessions)
            {
                session.Save();
            }
            _restartRuntime();
            NeedsRuntimeRestart = false; // 反映済み(エディタ範囲の変更は残す)
        }

        /// <summary>
        /// エディタを再起動して、起動時にしか読まれない設定を反映する。未保存の確認は終了と同じ経路を通るので、
        /// ここでは編集中の値を確定してから依頼するだけ(確認でキャンセルされれば何も起きない)。
        /// </summary>
        [RelayCommand]
        private void RestartEditor()
        {
            if (_restartEditor == null)
            {
                return;
            }
            foreach (ConfigEditSession session in _sessions)
            {
                session.Save();
            }
            _restartEditor();
        }

        /// <param name="typeReferences">
        /// 型参照の設定(<c>[TypeReference]</c>。例: 既定の GameRules)の候補を引く型の索引(スクリプトのスキーマを含むもの)。
        /// 設定クラスの索引はその設定の型しか持たないので、ページの索引へ重ねて渡す。null = 重ねない(候補は出ない)。
        /// </param>
        public SettingsWindowViewModel(IReadOnlyList<Type> pageTypes, IConfigService config,
            IUndoRedo? undo, IClipboardService? clipboard, IPropertyEditorRegistry editors,
            Action? restartRuntime = null, Action? restartEditor = null, TypeRegistry? typeReferences = null,
            string windowTitle = "Editor Preferences", Type? select = null)
        {
            WindowTitle = windowTitle;
            _restartRuntime = restartRuntime;
            _restartEditor = restartEditor;
            var pages = new List<SettingsPageViewModel>();
            foreach (Type type in pageTypes)
            {
                // ページごとに独立した編集セッション(write-through)を作る。
                ConfigEditSession session = config.Open(type);

                // 空の選択サービスを渡してデモ表示パスを避け、設定インスタンスを直接編集する。
                // VM は session 固有の registry と隔離した選択を持つ別インスタンス(共有 singleton ではない)。
                // 共有の編集子レジストリ(アセットピッカー等)を必ず渡す。省略すると DetailPanelViewModel が
                // 空のレジストリを黙って使い、型付き参照等が素の編集子へ落ちる(設定画面だけ見た目が違う事故)。
                var vm = new DetailPanelViewModel(undo, RegistryFor(session.Schema, typeReferences), new SelectionService(), clipboard,
                    editors: editors);
                vm.SetObject(session.Schema.Root, session.Target);

                string title = (session.Instance as ISettingsUIProvider)?.SettingsTitle ?? session.Schema.Section;
                pages.Add(new SettingsPageViewModel(title, session.Schema.Section, vm, type, config.FileOf(type)));
                _sessions.Add(session);

                // 変更をコアレスして保存(observable な設定のみ。複数発火を tick で1回に畳む)。
                bool savePending = false;
                void OnSettingChanged(object? _, PropertyChangedEventArgs e)
                {
                    // 起動時にしか読まれない設定([RequiresRestart])を触ったら、再起動の導線を出す。
                    // 判定はスキーマのメタで行う(設定クラスごとに書き分けない)。
                    NoteRestartScope(session.Schema.Root, e.PropertyName);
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
                // 詳細パネルの編集通知でも保存する: 変更通知を持たない設定や、配列の要素の中の編集(INPC では拾えない)も
                // 編集のたびに保存される(閉じるまで保存されないと、読み手 = cook・ブラシ等が開いている間ずっと古い値を使う)。
                // INPC と両方来ても保存は 1 回にまとまる(savePending)。
                void OnDetailEdited() => OnSettingChanged(null, new PropertyChangedEventArgs(null));
                vm.ValueChanged += OnDetailEdited;
                _detach.Add(() => vm.ValueChanged -= OnDetailEdited);
            }
            Pages = GroupByUsage(pages);
            if (Pages.Count > 0)
            {
                SelectedIndex = 0;
            }
            if (select != null)
            {
                SelectPage(select);
            }
        }

        /// <summary>
        /// 共有の設定(Project Settings)は使い道の見出しで分ける: ゲーム → 制作・cook(Docs/Design/EditorSettings.md §3)。
        /// 個人の設定(Editor Preferences)は見出し無し・並びはそのまま。
        /// </summary>
        private static IReadOnlyList<SettingsPageViewModel> GroupByUsage(List<SettingsPageViewModel> pages)
        {
            bool shared = pages.Count > 0 && pages.TrueForAll(page => page.SettingsType != null
                && ConfigService.SettingsFileTypeOf(page.SettingsType) == SettingsFileType.PerProject);
            if (!shared)
            {
                return pages;
            }
            static int GroupOf(SettingsPageViewModel page) => SettingsCatalog.UsageOf(page.SettingsType!) == SettingsUsage.Game ? 0 : 1;
            List<SettingsPageViewModel> ordered = System.Linq.Enumerable.ToList(System.Linq.Enumerable.OrderBy(pages, GroupOf)); // 安定ソート
            int previous = -1;
            foreach (SettingsPageViewModel page in ordered)
            {
                int group = GroupOf(page);
                if (group != previous)
                {
                    page.GroupHeader = group == 0 ? "ゲーム" : "制作・cook";
                    previous = group;
                }
            }
            return ordered;
        }

        /// <summary>この設定クラスのページを選ぶ(無ければ何もしない)。窓が既に開いているときの切り替えにも使う。</summary>
        public bool SelectPage(Type settingsType)
        {
            for (int i = 0; i < Pages.Count; i++)
            {
                if (Pages[i].SettingsType == settingsType)
                {
                    SelectedIndex = i;
                    return true;
                }
            }
            return false;
        }

        /// <summary>閉じたか(窓の側が開いている VM を覚えておくときの寿命の判定)。</summary>
        public bool IsClosed { get; private set; }

        /// <summary>閉じた(タブを閉じた)とき 1 回。窓の側が覚えている VM を捨てる合図。</summary>
        public event Action? Closed;

        /// <summary>変更されたプロパティが <c>[RequiresRestart]</c> 付きなら、必要な再起動範囲を記録する。</summary>
        // 型参照のプロパティを持つページだけ、型の索引を重ねる(設定の型が同じ id なら設定側を優先)。
        private static TypeRegistry RegistryFor(ConfigSchema schema, TypeRegistry? typeReferences)
        {
            if (typeReferences == null || !System.Linq.Enumerable.Any(schema.Root.Fields, static f => f.Type.IsTypeReference))
            {
                return schema.Registry;
            }
            var merged = new List<ZnType>(typeReferences.Types.Values);
            merged.AddRange(schema.Registry.Types.Values);
            return new TypeRegistry(schema.Registry.Version, merged);
        }

        private void NoteRestartScope(ZnClass root, string? propertyName)
        {
            if (string.IsNullOrEmpty(propertyName))
            {
                return;
            }
            foreach (Property field in root.Fields)
            {
                if (!string.Equals(field.Name, propertyName, StringComparison.Ordinal))
                {
                    continue;
                }
                switch (field.GetMeta("RequiresRestart"))
                {
                    case "Runtime":
                        NeedsRuntimeRestart = true;
                        break;
                    case "RuntimeAndEditor":
                        // エディタごと = ランタイムも上がり直る。ランタイムだけ再起動しても直らないので、
                        // ボタンは出さずに案内だけにする(押して「直らない」を体験させない)。
                        NeedsEditorRestart = true;
                        break;
                }
                return;
            }
        }

        partial void OnSelectedIndexChanged(int value)
        {
            if (value >= 0 && value < Pages.Count)
            {
                Subtitle = Pages[value].Subtitle;
            }
        }

        /// <summary>ウィンドウを閉じるときに呼ぶ: INPC 購読を解除し、全ページを最終フラッシュする。</summary>
        public void Close()
        {
            if (!IsClosed)
            {
                IsClosed = true;
                Closed?.Invoke();
            }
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
