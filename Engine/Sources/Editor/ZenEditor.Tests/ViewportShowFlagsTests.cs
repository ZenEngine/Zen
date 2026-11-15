using System.Linq;
using Xunit;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Viewport;
using ZenEditor.UI;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ビューポート「表示 ▾」ドロップダウンの項目構築(VM 側)のテスト。
    /// チェック機構(トグル・stay-open)自体は SearchPalette の UITests が担う。
    /// </summary>
    public class ViewportShowFlagsTests
    {
        [Fact]
        public void ShowFlagItems_GridToggle_RoundTripsThroughService()
        {
            var service = new ViewportService(); // 未接続(Channel なし)でも状態は保持される
            var vm = new ViewportViewModel(service);

            SearchPaletteItem grid = vm.BuildShowFlagItems().Single(i => i.DisplayName == "グリッド");
            Assert.True(grid.IsCheckable);
            Assert.True(grid.GetIsChecked!()); // サービス既定 ON を反映

            grid.SetIsChecked!(false); // パレットでのトグル相当
            Assert.False(vm.IsGridVisible);
            Assert.False(service.IsGridVisible); // 既存経路(SetGridVisible)に届く

            grid.SetIsChecked!(true);
            Assert.True(service.IsGridVisible);
        }

        [Fact]
        public void ShowFlagItems_EditorIconsToggle_RoundTripsThroughService()
        {
            var service = new ViewportService(); // 未接続(Channel なし)でも状態は保持される
            var vm = new ViewportViewModel(service);

            SearchPaletteItem icons = vm.BuildShowFlagItems().Single(i => i.DisplayName == "アイコン");
            Assert.True(icons.IsCheckable);
            Assert.True(icons.GetIsChecked!()); // サービス既定 ON を反映

            icons.SetIsChecked!(false);
            Assert.False(vm.IsEditorIconsVisible);
            Assert.False(service.IsEditorIconsVisible); // 既存経路(SetEditorIconsVisible)に届く

            icons.SetIsChecked!(true);
            Assert.True(service.IsEditorIconsVisible);
        }

        [Fact]
        public void ShowFlagItems_PostProcessFlags_AreListedUnderCategory()
        {
            var service = new ViewportService();
            var vm = new ViewportViewModel(service);

            // カタログ(表示名 + コンソール名 + ビット)の単一表がそのままパレットへ出る。
            foreach ((string category, ViewportShowFlagInfo[] group) in ViewportShowFlagCatalog.Groups)
            {
                foreach (ViewportShowFlagInfo info in group)
                {
                    SearchPaletteItem item = vm.BuildShowFlagItems().Single(i => i.DisplayName == info.DisplayName);
                    Assert.Equal(category, item.Detail);
                    Assert.True(item.IsCheckable);
                    // 既定はコリジョン以外 ON(全コライダーのワイヤは調べるときに出すもの)。
                    Assert.Equal(info.Flag != ViewportShowFlags.Collision, item.GetIsChecked!());
                }
            }
        }

        [Fact]
        public void ShowFlagItems_BloomToggle_RoundTripsThroughService()
        {
            var service = new ViewportService();
            var vm = new ViewportViewModel(service);

            SearchPaletteItem bloom = vm.BuildShowFlagItems().Single(i => i.DisplayName == "Bloom");
            bloom.SetIsChecked!(false);
            Assert.False(service.IsShown(ViewportShowFlags.Bloom));
            Assert.Equal(ViewportShowFlags.None, service.ShowFlags & ViewportShowFlags.Bloom);
            // 他のフラグは巻き込まない。
            Assert.True(service.IsShown(ViewportShowFlags.DepthOfField));

            bloom.SetIsChecked!(true);
            Assert.True(service.IsShown(ViewportShowFlags.Bloom));
        }

        [Fact]
        public void ShowFlags_PostProcessParentOff_HidesChildren()
        {
            var service = new ViewportService();

            // 親を落とすと子(Bloom/DOF/モーションブラー)はビットが立っていても「表示しない」。
            // C++ 側 RenderViewSettings::IsShown と同じ規則(判定の二重定義を避けるためミラーで持つ)。
            service.SetShowFlag(ViewportShowFlags.PostProcessing, false);
            Assert.False(service.IsShown(ViewportShowFlags.Bloom));
            Assert.False(service.IsShown(ViewportShowFlags.DepthOfField));
            Assert.False(service.IsShown(ViewportShowFlags.MotionBlur));
            // ビット自体は残っている = 親を戻せば子も戻る。
            Assert.NotEqual(ViewportShowFlags.None, service.ShowFlags & ViewportShowFlags.Bloom);
            // ライティング機能は親に従わない(UE も別グループ)。
            Assert.True(service.IsShown(ViewportShowFlags.Ssr));

            service.SetShowFlag(ViewportShowFlags.PostProcessing, true);
            Assert.True(service.IsShown(ViewportShowFlags.Bloom));
        }

        [Fact]
        public void PaneShowFlags_AreIndependentPerPaneAndFromMainViewport()
        {
            var service = new ViewportService();
            var main = new ViewportViewModel(service);
            ViewportService.SceneViewportPane paneA = service.ScenePanes[0];
            ViewportService.SceneViewportPane paneB = service.ScenePanes[1];
            var vmA = new SceneViewportPaneViewModel(service, paneA);
            var vmB = new SceneViewportPaneViewModel(service, paneB);

            // per-view 化の目的そのもの: 片方だけ SSR を落としても他方とメインは無傷。
            vmA.BuildShowFlagItems().Single(i => i.DisplayName == "SSR (画面空間反射)").SetIsChecked!(false);

            Assert.Equal(ViewportShowFlags.None, paneA.ShowFlags & ViewportShowFlags.Ssr);
            Assert.NotEqual(ViewportShowFlags.None, paneB.ShowFlags & ViewportShowFlags.Ssr);
            Assert.True(service.IsShown(ViewportShowFlags.Ssr)); // メインビューポートは無傷

            Assert.False(vmA.BuildShowFlagItems().Single(i => i.DisplayName == "SSR (画面空間反射)").GetIsChecked!());
            Assert.True(vmB.BuildShowFlagItems().Single(i => i.DisplayName == "SSR (画面空間反射)").GetIsChecked!());
        }

        [Fact]
        public void PaneShowFlags_PostProcessParentGatesChildren()
        {
            var service = new ViewportService();
            ViewportService.SceneViewportPane pane = service.ScenePanes[0];
            var vm = new SceneViewportPaneViewModel(service, pane);

            vm.BuildShowFlagItems().Single(i => i.DisplayName == "ポストプロセス (全体)").SetIsChecked!(false);

            // 親 OFF で子はチェックが外れて見える(ビットは残る = 親を戻せば復帰)。
            Assert.False(vm.BuildShowFlagItems().Single(i => i.DisplayName == "Bloom").GetIsChecked!());
            Assert.NotEqual(ViewportShowFlags.None, pane.ShowFlags & ViewportShowFlags.Bloom);
            // ライティング機能は親に従わない。
            Assert.True(vm.BuildShowFlagItems().Single(i => i.DisplayName == "SSAO").GetIsChecked!());

            vm.BuildShowFlagItems().Single(i => i.DisplayName == "ポストプロセス (全体)").SetIsChecked!(true);
            Assert.True(vm.BuildShowFlagItems().Single(i => i.DisplayName == "Bloom").GetIsChecked!());
        }

        [Fact]
        public void PaneShowFlags_DefaultMatchesMainViewportSoNothingIsSilentlyDisabled()
        {
            var service = new ViewportService();
            // 既定 = コリジョン以外 ON(C++ ShowFlags::Default と同じ)。メインとペインで揃える。
            Assert.Equal(ViewportShowFlags.All & ~ViewportShowFlags.Collision, ViewportShowFlags.Default);
            Assert.Equal(ViewportShowFlags.Default, service.ShowFlags);
            foreach (ViewportService.SceneViewportPane pane in service.ScenePanes)
            {
                // 既定が None だと wire の「0 = 未設定」解釈と噛み合わず、ペインだけ全機能 OFF に見える。
                Assert.Equal(ViewportShowFlags.Default, pane.ShowFlags);
            }
        }

        [Fact]
        public void ShowFlagItems_CollisionToggle_RoundTripsThroughService()
        {
            var service = new ViewportService();
            var vm = new ViewportViewModel(service);

            SearchPaletteItem collision = vm.BuildShowFlagItems().Single(i => i.DisplayName == "コリジョン");
            Assert.Equal("コンポーネント可視化", collision.Detail);
            Assert.False(collision.GetIsChecked!()); // 既定 OFF
            collision.SetIsChecked!(true);
            Assert.True(service.IsShown(ViewportShowFlags.Collision));
            // 同じグループの他のギズモは巻き込まない(型別に切れること)。
            Assert.True(service.IsShown(ViewportShowFlags.LightGizmos));
            Assert.True(service.IsShown(ViewportShowFlags.ReflectionProbeGizmos));

            collision.SetIsChecked!(false);
            Assert.False(service.IsShown(ViewportShowFlags.Collision));
            Assert.True(service.IsShown(ViewportShowFlags.LightGizmos));
        }

        [Fact]
        public void ShowFlagCatalog_ConsoleNamesAreUniqueAndNonEmpty()
        {
            // コンソール名は C++ EngineLoop の g_showFlagNames と一致させる契約。重複すると
            // viewport.show が別フラグを切ってしまうので、表としての健全性だけ機械で押さえる。
            string[] names = ViewportShowFlagCatalog.AllItems
                .Select(i => i.ConsoleName)
                .ToArray();
            Assert.All(names, n => Assert.False(string.IsNullOrWhiteSpace(n)));
            Assert.Equal(names.Length, names.Distinct().Count());
            // ビットも 1 つずつ別(All に全部入っていること)。
            ViewportShowFlags union = ViewportShowFlagCatalog.AllItems
                .Aggregate(ViewportShowFlags.None, (acc, i) => acc | i.Flag);
            Assert.Equal(ViewportShowFlags.All, union);
        }

        [Fact]
        public void ShowFlagItems_GiProbesToggle_RoundTripsThroughService()
        {
            var service = new ViewportService(); // 未接続(Channel なし)でも状態は保持される
            var vm = new ViewportViewModel(service);

            SearchPaletteItem probes = vm.BuildShowFlagItems().Single(i => i.DisplayName == "GI プローブ球");
            Assert.True(probes.IsCheckable);
            Assert.False(probes.GetIsChecked!()); // viewport.giprobes の既定は OFF

            int notified = 0;
            service.GiProbesVisibilityChanged += () => notified++;

            probes.SetIsChecked!(true);
            Assert.True(service.IsGiProbesVisible);
            Assert.Equal(1, notified);

            probes.SetIsChecked!(false);
            Assert.False(service.IsGiProbesVisible);
            Assert.Equal(2, notified);
        }

        [Fact]
        public void ToggleEditorIcons_FlipsStateAndNotifies()
        {
            // ビューポート内 G キーの転送先("Viewport.ToggleEditorIcons" コマンド)が呼ぶ入口。
            var service = new ViewportService();
            int notified = 0;
            service.EditorIconsVisibilityChanged += () => notified++;

            service.ToggleEditorIcons();
            Assert.False(service.IsEditorIconsVisible);
            service.ToggleEditorIcons();
            Assert.True(service.IsEditorIconsVisible);
            Assert.Equal(2, notified);
        }

        [Fact]
        public void SetGizmoMode_UpdatesServiceAndNotifies()
        {
            // ツールバーのモードボタン(SetGizmoModeCommand)が呼ぶ入口。既定 Translate(0)。
            var service = new ViewportService();
            int notified = 0;
            service.GizmoModeChanged += () => notified++;

            service.SetGizmoMode(3); // Select
            Assert.Equal(3, service.GizmoMode);
            service.SetGizmoMode(3); // 同値は無視(イベント・送信なし)
            Assert.Equal(1, notified);
            service.SetGizmoMode(1); // Rotate
            Assert.Equal(1, service.GizmoMode);
            Assert.Equal(2, notified);
        }

        [Fact]
        public void ApplyRemoteGizmoState_UpdatesModeWithoutResend()
        {
            // ランタイム発(Q/W/E/R キー)の変更適用。モード変化は通知される(UI 追従用)。
            var service = new ViewportService();
            int notified = 0;
            service.GizmoModeChanged += () => notified++;

            service.ApplyRemoteGizmoState(mode: 2, space: 0);
            Assert.Equal(2, service.GizmoMode);
            Assert.Equal(1, notified);
            service.ApplyRemoteGizmoState(mode: 2, space: 0); // 同値は通知しない
            Assert.Equal(1, notified);
        }

        [Fact]
        public void SetViewportSplit_UpdatesServiceAndNotifies()
        {
            // ツールバーの 4 分割トグル(viewport.split)が呼ぶ入口。既定=単面。
            var service = new ViewportService();
            int notified = 0;
            service.ViewportSplitChanged += () => notified++;

            Assert.False(service.IsViewportSplit);
            service.SetViewportSplit(true);
            Assert.True(service.IsViewportSplit);
            service.SetViewportSplit(true); // 同値は無視(イベント・送信なし)
            Assert.Equal(1, notified);
            service.ToggleViewportSplit();
            Assert.False(service.IsViewportSplit);
            Assert.Equal(2, notified);
        }

        [Fact]
        public void MaximizedPane_TogglesAndFollowsSplitState()
        {
            // ペイン最大化(このビューを最大化ボタン)の状態機械。分割 OFF 中は無視・分割解除で解除。
            var service = new ViewportService();
            int notified = 0;
            service.MaximizedPaneChanged += () => notified++;

            service.SetMaximizedPane(1); // 分割 OFF 中は無視
            Assert.Equal(-1, service.MaximizedPane);

            service.SetViewportSplit(true);
            service.SetMaximizedPane(1);
            Assert.Equal(1, service.MaximizedPane);
            Assert.True(service.IsPaneVisible(service.ScenePanes[0]));  // sessionId=1(最大化中)
            Assert.False(service.IsPaneVisible(service.ScenePanes[1])); // sessionId=2(隠れる=閉じる)

            service.ToggleMaximizedPane(1); // もう一度で 2x2 へ
            Assert.Equal(-1, service.MaximizedPane);
            Assert.True(service.IsPaneVisible(service.ScenePanes[1]));

            service.SetMaximizedPane(0);    // メイン最大化=追加ペイン全部隠れる
            Assert.False(service.IsPaneVisible(service.ScenePanes[0]));

            service.SetViewportSplit(false); // 分割解除で最大化も解除
            Assert.Equal(-1, service.MaximizedPane);
            Assert.Equal(4, notified);
        }

        [Fact]
        public void ShowFlagItems_DoNotContainGizmoSpace()
        {
            // ギズモ軸空間(World/Local)は「表示」の意味ではないのでこのメニューに入れない。
            var vm = new ViewportViewModel(new ViewportService());
            Assert.DoesNotContain(vm.BuildShowFlagItems(), i => i.DisplayName.Contains("ローカル"));
        }
    }
}
