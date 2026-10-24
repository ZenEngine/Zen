using System.Collections.ObjectModel;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;

namespace ZenEditor.UI
{
    /// <summary>
    /// タブ式のアセットエディタ窓(自前クローム)。中身は <see cref="EditorTabHostPanel"/> で、
    /// この窓はタイトルバー相当(キャプションボタン・空き領域ドラッグ・最大化)と
    /// 「空になったら閉じる」「アクティブタブ名→窓タイトル」だけを担う。
    /// メインウィンドウも同じパネルを持つため、タブは窓⇔メインウィンドウ間で相互にドッキングできる。
    /// </summary>
    public partial class EditorTabWindow : Window
    {
        /// <summary>タブ管理の本体(ドラッグ分離/合流/挿入プレビューはパネル側)。</summary>
        public EditorTabHostPanel Panel => HostPanel;

        public ObservableCollection<EditorTab> Tabs => HostPanel.Tabs;

        public EditorTab? ActiveTab => HostPanel.ActiveTab;

        /// <summary>開いているタブ専用窓(最後にアクティブ化した順。メインウィンドウのホストは含まない)。</summary>
        public static IReadOnlyList<EditorTabWindow> OpenWindows =>
            EditorTabHostPanel.Hosts
                .Select(h => h.HostWindow)
                .OfType<EditorTabWindow>()
                .Distinct()
                .ToList();

        /// <summary>タイトルバーのメニュー(アクティブタブのメニューがここへ入る)。</summary>
        public Menu TitleBarMenu => TitleBar.Menu;

        public EditorTabWindow()
        {
            InitializeComponent();

            HostPanel.EmptyAreaPointerPressed += BeginMoveDragWithoutMenu;
            HostPanel.EmptyAreaDoubleTapped += ToggleMaximize;
            HostPanel.Emptied += Close;
            // メニュー差し替えは**同期で**行うこと(タブのドラッグ分離は detach → 新窓 attach を
            // 同一イベント内で行うため、遅延させると MenuItem 群の二重親付けでクラッシュする)。
            HostPanel.ChromeChanged += RefreshChrome;
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == OffScreenMarginProperty)
            {
                Root.Margin = OffScreenMargin;
            }
        }

        /// <summary>
        /// どの要素も処理しなかった Undo / Redo のキー(フォーカスがタブの中身の外にある等)を、アクティブなタブの
        /// Undo 履歴へ届ける(<see cref="IEditorTabDocument.UndoHistory"/>)。メインウィンドウと同じ約束。
        /// </summary>
        protected override void OnKeyDown(KeyEventArgs e)
        {
            base.OnKeyDown(e);
            if (e.Handled || HostPanel.ActiveTab?.Document?.UndoHistory is not { } history)
            {
                return;
            }
            bool ctrl = (e.KeyModifiers & KeyModifiers.Control) != 0;
            bool shift = (e.KeyModifiers & KeyModifiers.Shift) != 0;
            if (ctrl && e.Key == Key.Z && !shift)
            {
                if (history.CanUndo)
                {
                    history.Undo();
                }
                e.Handled = true;
            }
            else if (ctrl && (e.Key == Key.Y || e.Key == Key.Z && shift))
            {
                if (history.CanRedo)
                {
                    history.Redo();
                }
                e.Handled = true;
            }
        }

        protected override void OnClosed(EventArgs e)
        {
            // 窓クローズ=残タブ全クローズ。購読解除/セッション終了は各タブの Closed 側の責務。
            HostPanel.EmptyAreaPointerPressed -= BeginMoveDragWithoutMenu;
            HostPanel.EmptyAreaDoubleTapped -= ToggleMaximize;
            HostPanel.Emptied -= Close; // CloseAllTabs で再入クローズしない
            HostPanel.ChromeChanged -= RefreshChrome;
            HostPanel.CloseAllTabs();
            base.OnClosed(e);
        }

        /// <summary>
        /// タブを開く。最後にアクティブだったタブホスト(メインウィンドウ含む)があればそこへ追加、
        /// 無ければ新しいタブ窓を作る(ブラウザの「既存ウィンドウに新しいタブ」と同じ既定)。
        /// </summary>
        public static void Open(EditorTab tab)
        {
            EditorTabHostPanel? host = EditorTabHostPanel.MostRecentVisible();
            if (host == null)
            {
                var window = new EditorTabWindow();
                window.Panel.AddTab(tab);
                window.Show();
                window.Activate();
            }
            else
            {
                host.AddTab(tab);
                host.HostWindow?.Activate();
            }
        }

        /// <summary>
        /// 同じキーのタブを全ホスト(メインウィンドウ含む)から探す。無ければ null。
        /// 再利用側は <see cref="EditorTab.Activate"/>(+<see cref="EditorTab.RequestAttention"/>)し、
        /// 必要なら <see cref="EditorTab.Document"/> を引いて再設定する(ReferenceViewer の中心差し替え等)。
        /// </summary>
        public static EditorTab? Find(object dedupeKey)
        {
            foreach (EditorTabHostPanel host in EditorTabHostPanel.Hosts)
            {
                foreach (EditorTab tab in host.Tabs)
                {
                    if (Equals(tab.DedupeKey, dedupeKey))
                    {
                        return tab;
                    }
                }
            }
            return null;
        }

        /// <summary>
        /// 同じキー(通常はアセット id)のタブが既に開いていれば、新規オープンせず前面化+点滅で誘導する。
        /// アセットエディタは開く前に必ずこれを通す(AssetEditorService の集中ガードが呼ぶ)。
        /// </summary>
        public static bool TryActivateExisting(object dedupeKey)
        {
            if (Find(dedupeKey) is not { } tab)
            {
                return false;
            }
            tab.Activate();
            tab.RequestAttention();
            return true;
        }

        /// <summary>
        /// ドキュメント契約(<see cref="IEditorTabDocument"/>)からタブを作って開く。タイトル/メニューの
        /// 追従・「閉じる」結線・クローズ時の後始末まで配線するので、呼び出し側は view + document を
        /// 渡すだけでタブ/ドッキング対応になる。dedupeKey は二重オープン検出用(<see cref="Find"/> /
        /// <see cref="TryActivateExisting"/> の対象になる)。
        /// </summary>
        public static EditorTab Open(Control content, IEditorTabDocument document, object? dedupeKey = null)
        {
            var tab = new EditorTab
            {
                Title = document.TabTitle,
                Content = content,
                MenuItems = document.TabMenuItems,
                IsDirty = document.IsDirty,
                DedupeKey = dedupeKey,
                Document = document,
            };
            // どのプロパティ由来かは問わず読み直す(名前の対応表を持たない。同値代入は no-op)。
            System.ComponentModel.PropertyChangedEventHandler follow = (_, _) =>
            {
                tab.Title = document.TabTitle;
                tab.MenuItems = document.TabMenuItems;
                tab.IsDirty = document.IsDirty;
            };
            document.PropertyChanged += follow;
            document.CloseTab = tab.Close; // 設定時にメニューを作り直す実装がある=follow 購読後に行う
            tab.Closed += () =>
            {
                document.PropertyChanged -= follow;
                document.OnTabClosed();
            };
            Open(tab);
            return tab;
        }

        public void AddTab(EditorTab tab, int index = -1, bool activate = true) =>
            HostPanel.AddTab(tab, index, activate);

        public void ActivateTab(EditorTab tab) => HostPanel.ActivateTab(tab);

        public void CloseTab(EditorTab tab) => HostPanel.CloseTab(tab);

        public void DetachTab(EditorTab tab) => HostPanel.DetachTab(tab);

        private void ToggleMaximize() =>
            WindowState = WindowState == WindowState.Maximized ? WindowState.Normal : WindowState.Maximized;

        private void BeginMoveDragWithoutMenu(PointerPressedEventArgs e)
        {
            using IDisposable suppression = SuppressMenu();
            BeginMoveDrag(e);
        }

        internal IDisposable SuppressMenu() => TitleBar.SuppressMenu();

        private int _tabDragChromeSuppressionCount;

        /// <summary>
        /// タブドラッグ中のクローム抑制。タイトルバー行(タイトル文字・メニュー・キャプションボタン)を
        /// まるごと隠してタブ列を最上段にし、「窓ではなくタブを掴んでいる」見た目にする。
        /// スコープ破棄で元に戻る(ネスト可、最も外側の破棄で復帰)。
        /// </summary>
        internal IDisposable SuppressChromeForTabDrag()
        {
            if (_tabDragChromeSuppressionCount++ == 0)
            {
                TitleBar.IsVisible = false;
            }
            return new TabDragChromeSuppression(this);
        }

        private void ReleaseTabDragChromeSuppression()
        {
            if (_tabDragChromeSuppressionCount == 0 || --_tabDragChromeSuppressionCount != 0)
            {
                return;
            }
            TitleBar.IsVisible = true;
        }

        private sealed class TabDragChromeSuppression(EditorTabWindow owner) : IDisposable
        {
            private EditorTabWindow? _owner = owner;

            public void Dispose()
            {
                EditorTabWindow? current = Interlocked.Exchange(ref _owner, null);
                current?.ReleaseTabDragChromeSuppression();
            }
        }

        // タイトル文字は EditorTitleBar が Window.Title 追従で表示する。メニューはアクティブタブのもの。
        private void RefreshChrome()
        {
            Title = ActiveTab?.Title is { Length: > 0 } title ? $"{title} - Zen" : "Zen Editor";
            TitleBar.Menu.ItemsSource = ActiveTab?.MenuItems;
        }
    }
}
