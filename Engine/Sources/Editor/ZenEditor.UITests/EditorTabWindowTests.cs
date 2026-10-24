using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Shapes;
using Avalonia.Headless.XUnit;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.Controls;
using ZenEditor.UI;

namespace ZenEditor.UITests
{
    /// <summary>
    /// EditorTabHostPanel / EditorTabWindow(Chrome 風タブ)のタブ運用のヘッドレステスト。
    /// 追加/アクティブ切替/クローズ通知/ホスト間の移設(ドラッグ合流の中核 API)/常設タブ/
    /// 挿入プレビューとアクティブタブ連動メニューを検証する。ポインタ操作そのもの(ドラッグ)は対象外。
    /// </summary>
    public sealed class EditorTabWindowTests
    {
        private static EditorTab NewTab(string title) =>
            new() { Title = title, Content = new Border() };

        [AvaloniaFact]
        public void TabIcon_TracksChanges_CollapsesWhenMissing_AndSurvivesTransfer()
        {
            var tab = NewTab("Asset");
            var source = new EditorTabWindow();
            var target = new EditorTabWindow();
            source.AddTab(tab);
            source.Show();
            target.Show();
            try
            {
                Avalonia.Controls.Image FindIcon(EditorTabWindow window) => window.GetVisualDescendants()
                    .OfType<Avalonia.Controls.Image>().Single(i => i.Name == "PART_TabIcon");
                source.UpdateLayout();
                var icon = FindIcon(source);
                Assert.False(icon.IsVisible);
                Assert.Equal(default, icon.DesiredSize);

                var prefab = ZenEditor.AssetTools.AssetTypeIcons.ResolveOptional(AssetTypeId.Hash("Zen.Prefab"));
                Assert.NotNull(prefab);
                tab.Icon = prefab;
                source.UpdateLayout();
                Assert.True(icon.IsVisible);
                Assert.Same(prefab, icon.Source);
                Assert.Equal(16, icon.Bounds.Width);

                source.DetachTab(tab);
                target.AddTab(tab);
                target.UpdateLayout();
                Assert.Same(prefab, FindIcon(target).Source);

                tab.Icon = ZenEditor.AssetTools.AssetTypeIcons.ResolveOptional(AssetTypeId.Hash("Plugin.Unsupported"));
                target.UpdateLayout();
                Assert.False(FindIcon(target).IsVisible);
                Assert.Equal(default, FindIcon(target).DesiredSize);
            }
            finally { source.Close(); target.Close(); }
        }

        [AvaloniaFact]
        public void PermanentTab_ReceivesIconBeforeCreation_AndTracksReplacement()
        {
            var host = new EditorTabHostPanel
            {
                PermanentTabIcon = ZenEditor.AssetTools.AssetTypeIcons.Level,
                PermanentContent = new Border(),
            };
            Assert.Same(ZenEditor.AssetTools.AssetTypeIcons.Level, host.Tabs.Single().Icon);
            host.PermanentTabIcon = null;
            Assert.Null(host.Tabs.Single().Icon);
        }

        [AvaloniaFact]
        public void Open_ReusesLastActiveHost_AndActivatesNewTab()
        {
            EditorTab a = NewTab("A");
            var window = new EditorTabWindow();
            window.AddTab(a);
            window.Show();
            Dispatcher.UIThread.RunJobs();

            EditorTab b = NewTab("B");
            EditorTabWindow.Open(b); // 既存ホストへタブ追加(新窓を作らない)

            Assert.Same(window.Panel, b.Host);
            Assert.Equal(new[] { a, b }, window.Tabs);
            Assert.Same(b, window.ActiveTab);
            Assert.True(b.IsActive);
            Assert.False(a.IsActive);
            Assert.True(b.Content.IsVisible);
            Assert.False(a.Content.IsVisible);

            window.Close();
        }

        [AvaloniaFact]
        public void CloseTab_RaisesClosed_AndActivatesNeighbor()
        {
            EditorTab a = NewTab("A");
            EditorTab b = NewTab("B");
            var window = new EditorTabWindow();
            window.AddTab(a);
            window.AddTab(b);
            window.Show();
            Dispatcher.UIThread.RunJobs();

            var closed = new List<string>();
            a.Closed += () => closed.Add("A");
            b.Closed += () => closed.Add("B");

            window.CloseTab(b); // アクティブタブを閉じる → 隣がアクティブに
            Assert.Equal(new[] { "B" }, closed);
            Assert.Same(a, window.ActiveTab);
            Assert.Null(b.Host);

            window.CloseTab(a); // 最後のタブ → 窓ごと閉じる(Emptied)
            Assert.Equal(new[] { "B", "A" }, closed);
            Assert.DoesNotContain(window, EditorTabWindow.OpenWindows);
        }

        [AvaloniaFact]
        public void WindowClose_ClosesAllRemainingTabs()
        {
            EditorTab a = NewTab("A");
            EditorTab b = NewTab("B");
            var window = new EditorTabWindow();
            window.AddTab(a);
            window.AddTab(b);
            window.Show();
            Dispatcher.UIThread.RunJobs();

            var closed = new List<string>();
            a.Closed += () => closed.Add("A");
            b.Closed += () => closed.Add("B");

            window.Close(); // キャプションの X 相当
            Assert.Contains("A", closed);
            Assert.Contains("B", closed);
            Assert.Null(a.Host);
            Assert.Null(b.Host);
            Assert.Null(window.ActiveTab);
            Assert.False(a.IsActive);
            Assert.False(b.IsActive);
            Assert.False(a.Content.IsVisible);
            Assert.False(b.Content.IsVisible);
            Assert.True(a.IsClosed);
            Assert.True(b.IsClosed);
        }

        [AvaloniaFact]
        public void AddTab_RejectsOwnedAndClosedTabs()
        {
            EditorTab tab = NewTab("A");
            var source = new EditorTabHostPanel();
            var target = new EditorTabHostPanel();

            source.AddTab(tab);
            Assert.Throws<InvalidOperationException>(() => target.AddTab(tab));

            source.CloseTab(tab);
            Assert.True(tab.IsClosed);
            Assert.Throws<InvalidOperationException>(() => target.AddTab(tab));
        }

        [AvaloniaFact]
        public void DetachTab_TransfersToAnotherHost_WithoutClosedEvent()
        {
            EditorTab a = NewTab("A");
            EditorTab b = NewTab("B");
            var source = new EditorTabWindow();
            source.AddTab(a);
            source.AddTab(b);
            source.Show();
            Dispatcher.UIThread.RunJobs();

            bool bClosed = false;
            b.Closed += () => bClosed = true;

            // ドラッグ分離→合流の中核: Detach は Closed を発火せず、別ホストへそのまま載せ替えられる。
            var target = new EditorTabWindow();
            target.Show();
            source.DetachTab(b);
            target.AddTab(b, index: 0);
            Dispatcher.UIThread.RunJobs();

            Assert.False(bClosed);
            Assert.Same(target.Panel, b.Host);
            Assert.Equal(new[] { b }, target.Tabs);
            Assert.Equal(new[] { a }, source.Tabs);
            Assert.Same(b, target.ActiveTab);
            Assert.True(b.Content.GetVisualRoot() == target); // コンテンツも移設済み

            source.Close();
            target.Close();
        }

        [AvaloniaFact]
        public void DetachLastTab_ClosesEmptyWindow()
        {
            EditorTab a = NewTab("A");
            var window = new EditorTabWindow();
            window.AddTab(a);
            window.Show();
            Dispatcher.UIThread.RunJobs();

            var target = new EditorTabWindow();
            target.Show();
            window.DetachTab(a);
            target.AddTab(a);

            Assert.DoesNotContain(window, EditorTabWindow.OpenWindows); // 空になった窓は自動クローズ
            Assert.Same(target.Panel, a.Host);
            target.Close();
        }

        [AvaloniaFact]
        public void PermanentTab_CannotClose_AndKeepsHostAlive()
        {
            // メインウィンドウ相当: 常設タブ(Level)+ ドッキングされたアセットタブ。
            var panel = new EditorTabHostPanel { PermanentContent = new Border() };
            var host = new Window { Content = panel };
            host.Show();
            Dispatcher.UIThread.RunJobs();

            Assert.Single(panel.Tabs);
            EditorTab level = panel.Tabs[0];
            Assert.True(level.IsPermanent);

            panel.CloseTab(level); // 常設タブは閉じない
            Assert.Single(panel.Tabs);

            EditorTab asset = NewTab("Asset");
            panel.AddTab(asset);
            Assert.Same(asset, panel.ActiveTab);

            bool emptied = false;
            panel.Emptied += () => emptied = true;
            panel.CloseTab(asset); // アセットタブを閉じても常設タブが残る=Emptied しない
            Assert.False(emptied);
            Assert.Same(level, panel.ActiveTab);

            host.Close();
        }

        [AvaloniaFact]
        public void DropIndicator_ShowsAtInsertionIndex()
        {
            EditorTab a = NewTab("A");
            var window = new EditorTabWindow();
            window.AddTab(a);
            window.Show();
            Dispatcher.UIThread.RunJobs();

            Rectangle indicator = window.GetVisualDescendants().OfType<Rectangle>()
                .Single(r => r.Name == "DropIndicator");
            Assert.False(indicator.IsVisible);

            window.Panel.ShowDropIndicatorAt(1); // タブ末尾の境界にプレビュー
            Assert.True(indicator.IsVisible);

            window.Panel.HideDropIndicator();
            Assert.False(indicator.IsVisible);

            window.Close();
        }

        [AvaloniaFact]
        public void ActiveTabMenu_ShowsAndSwitchesWithTabs()
        {
            var menuItems = new List<Control> { new MenuItem { Header = "File" } };
            EditorTab withMenu = NewTab("WithMenu");
            withMenu.MenuItems = menuItems;
            EditorTab noMenu = NewTab("NoMenu");

            var window = new EditorTabWindow();
            window.AddTab(withMenu);
            window.AddTab(noMenu, activate: false);
            window.Show();
            Dispatcher.UIThread.RunJobs();

            // アクティブタブのメニューはタイトルバーのメニューへ入る(MainWindow と同じ並び)。
            Assert.Same(menuItems, window.TitleBarMenu.ItemsSource);

            window.ActivateTab(noMenu); // メニュー無しタブ → 項目なし
            Assert.Null(window.TitleBarMenu.ItemsSource);

            window.ActivateTab(withMenu);
            Assert.Same(menuItems, window.TitleBarMenu.ItemsSource);

            window.Close();
        }

        [AvaloniaFact]
        public void MenuSuppression_IsNestedAndRestoresPreviousVisibility()
        {
            var window = new EditorTabWindow();
            window.Show();
            Dispatcher.UIThread.RunJobs();
            EditorTitleBar titleBar = window.GetVisualDescendants().OfType<EditorTitleBar>().Single();

            window.TitleBarMenu.IsVisible = true;
            using (IDisposable outer = titleBar.SuppressMenu())
            {
                Assert.False(window.TitleBarMenu.IsVisible);
                using (titleBar.SuppressMenu())
                {
                    Assert.False(window.TitleBarMenu.IsVisible);
                }
                Assert.False(window.TitleBarMenu.IsVisible);
            }
            Assert.True(window.TitleBarMenu.IsVisible);

            window.TitleBarMenu.IsVisible = false;
            using (titleBar.SuppressMenu())
            {
                Assert.False(window.TitleBarMenu.IsVisible);
            }
            Assert.False(window.TitleBarMenu.IsVisible);

            window.Close();
        }

        /// <summary>タブ化契約のテスト用ドキュメント(タイトル/メニュー変化と結線の観測)。</summary>
        private sealed class FakeDocument : IEditorTabDocument
        {
            public event System.ComponentModel.PropertyChangedEventHandler? PropertyChanged;

            private string _title = "Doc";
            public string TabTitle
            {
                get => _title;
                set
                {
                    _title = value;
                    PropertyChanged?.Invoke(this,
                        new System.ComponentModel.PropertyChangedEventArgs(nameof(TabTitle)));
                }
            }

            private System.Collections.IEnumerable? _menuItems;
            public System.Collections.IEnumerable? TabMenuItems
            {
                get => _menuItems;
                set
                {
                    _menuItems = value;
                    PropertyChanged?.Invoke(this,
                        new System.ComponentModel.PropertyChangedEventArgs(nameof(TabMenuItems)));
                }
            }

            public System.Action? Close;
            public System.Action? CloseTab { set => Close = value; }

            public int ClosedCount;
            public void OnTabClosed() => ClosedCount++;

            private bool _isDirty;
            public bool IsDirty
            {
                get => _isDirty;
                set
                {
                    _isDirty = value;
                    PropertyChanged?.Invoke(this,
                        new System.ComponentModel.PropertyChangedEventArgs(nameof(IsDirty)));
                }
            }
        }

        [AvaloniaFact]
        public void DocumentOpen_DirtyFollowsIntoTabMark()
        {
            var document = new FakeDocument { TabTitle = "Doc", IsDirty = true };
            EditorTab tab = EditorTabWindow.Open(new Border(), document);
            Dispatcher.UIThread.RunJobs();

            // 初期値が写り、見出し横の * が見える(未保存印はタブ側の一箇所だけ)。
            Assert.True(tab.IsDirty);
            TextBlock mark = DirtyMark(tab);
            Assert.True(mark.IsVisible);

            // * は見出しの真横(タブ右端に寄らない)。短い見出しでもタブ幅は MinTabWidth 以上あるので余白が出る。
            TextBlock title = tab.Host!.GetVisualDescendants().OfType<TextBlock>()
                .Single(t => t.Classes.Contains("tabTitle") && ReferenceEquals(t.DataContext, tab));
            Point? titleRight = title.TranslatePoint(new Point(title.Bounds.Width, 0), tab.Host!);
            Point? markLeft = mark.TranslatePoint(new Point(0, 0), tab.Host!);
            Assert.NotNull(titleRight);
            Assert.NotNull(markLeft);
            Assert.InRange(markLeft!.Value.X - titleRight!.Value.X, 0.0, 4.0);

            document.IsDirty = false;
            Dispatcher.UIThread.RunJobs();
            Assert.False(tab.IsDirty);
            Assert.False(DirtyMark(tab).IsVisible);

            Window? host = tab.Host?.HostWindow;
            tab.Close();
            host?.Close();
        }

        [AvaloniaFact]
        public void PermanentTab_DirtyFollowsHostProperty()
        {
            var panel = new EditorTabHostPanel { PermanentContent = new Border() };
            var window = new Window { Content = panel };
            window.Show();
            Dispatcher.UIThread.RunJobs();

            EditorTab permanent = panel.Tabs.Single(t => t.IsPermanent);
            Assert.False(permanent.IsDirty);
            panel.PermanentTabIsDirty = true;
            Assert.True(permanent.IsDirty);
            panel.PermanentTabIsDirty = false;
            Assert.False(permanent.IsDirty);
            window.Close();
        }

        private static TextBlock DirtyMark(EditorTab tab) =>
            tab.Host!.GetVisualDescendants().OfType<TextBlock>()
                .Single(t => t.Name == "PART_DirtyMark" && ReferenceEquals(t.DataContext, tab));

        [AvaloniaFact]
        public void DedupeKey_FindsAndActivatesExisting()
        {
            var document = new FakeDocument { TabTitle = "Doc" };
            EditorTab tab = EditorTabWindow.Open(new Border(), document, dedupeKey: "Tool:X");
            Dispatcher.UIThread.RunJobs();

            // Document はタブから引ける(再利用時の再ターゲット用)。
            Assert.Same(document, tab.Document);
            Assert.Same(tab, EditorTabWindow.Find("Tool:X"));
            Assert.Null(EditorTabWindow.Find("Tool:Y"));

            Assert.True(EditorTabWindow.TryActivateExisting("Tool:X"));
            Assert.False(EditorTabWindow.TryActivateExisting("Tool:Y"));

            // キーは差し替え可能(ReferenceViewer の中心アセット追従)。
            tab.DedupeKey = "Tool:Y";
            Assert.Null(EditorTabWindow.Find("Tool:X"));
            Assert.Same(tab, EditorTabWindow.Find("Tool:Y"));

            Window? host = tab.Host?.HostWindow;
            tab.Close();
            Assert.Null(EditorTabWindow.Find("Tool:Y")); // クローズ後は見つからない
            host?.Close();
        }

        [AvaloniaFact]
        public void DocumentOpen_WiresTitleMenuCloseAndCleanup()
        {
            var document = new FakeDocument { TabTitle = "Doc — A" };
            EditorTab tab = EditorTabWindow.Open(new Border(), document);
            Dispatcher.UIThread.RunJobs();

            // 初期値とクローズ操作が結線されている
            Assert.Equal("Doc — A", tab.Title);
            Assert.Null(tab.MenuItems);
            Assert.NotNull(document.Close);

            // ドキュメント側の変化にタブが追従する(プロパティ名の対応表なし=何でも読み直し)
            document.TabTitle = "Doc — B";
            Assert.Equal("Doc — B", tab.Title);
            var menuItems = new List<Control> { new MenuItem { Header = "File" } };
            document.TabMenuItems = menuItems;
            Assert.Same(menuItems, tab.MenuItems);

            // CloseTab に注入された操作でタブが閉じ、後始末(OnTabClosed)が 1 回呼ばれる
            Window? host = tab.Host?.HostWindow;
            document.Close!();
            Assert.Equal(1, document.ClosedCount);
            Assert.Null(tab.Host);

            // クローズ後は追従購読も切れている
            document.TabTitle = "Doc — C";
            Assert.Equal("Doc — B", tab.Title);
            host?.Close();
        }
    }
}
