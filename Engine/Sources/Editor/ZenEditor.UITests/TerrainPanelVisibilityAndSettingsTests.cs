using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.Threading;
using Xunit;
using ZenEditor.App.Viewport;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Views;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;
using ZenEditor.UI;
using ZenEditor.UndoRedo;

namespace ZenEditor.UITests
{
    /// <summary>
    /// Terrain パネルまわり(2026-09-30 のユーザー指摘):
    /// <list type="bullet">
    /// <item>ブラシの道具はパネルが見えている間だけ(タブの裏に回したら「選択」へ戻す = ビューポートのクリックで選択できる)</item>
    /// <item>属性の定義(プロジェクト共通)はプロジェクト設定(Config/Terrain.toml)= ゲーム設定のページで編集する</item>
    /// <item>ブラシのマスクはテクスチャアセットを選ぶ(ファイル選択ではない)</item>
    /// </list>
    /// </summary>
    public sealed class TerrainPanelVisibilityAndSettingsTests
    {
        [AvaloniaFact]
        public void HidingThePanelBehindAnotherTab_ReturnsToTheSelectTool()
        {
            var viewport = new ViewportService();
            using var panelVm = new TerrainToolPanelViewModel(viewport, new TerrainToolState(), new CommandRegistry(), new UndoRedoHistory());
            var terrainTab = new TabItem { Header = "Terrain", Content = new TerrainToolPanelView { DataContext = panelVm } };
            var detailsTab = new TabItem { Header = "Details", Content = new TextBlock { Text = "details" } };
            var tabs = new TabControl { ItemsSource = new[] { terrainTab, detailsTab } };
            var window = new Window { Content = tabs, Width = 400, Height = 600 };
            window.Show();
            tabs.SelectedIndex = 0;
            Dispatcher.UIThread.RunJobs();

            panelVm.SelectToolCommand.Execute("paint");
            Assert.True(viewport.TerrainBrush.Enabled);

            // 詳細パネルのタブへ: パネルが画面から外れる → 道具は選択へ(ビューポートのクリックがブラシに取られない)。
            tabs.SelectedIndex = 1;
            Dispatcher.UIThread.RunJobs();
            Assert.False(viewport.TerrainBrush.Enabled);

            // 戻しても道具は勝手に戻らない(選び直す)。見えている間はブラシを有効にできる。
            tabs.SelectedIndex = 0;
            Dispatcher.UIThread.RunJobs();
            Assert.False(viewport.TerrainBrush.Enabled);
            panelVm.SelectToolCommand.Execute("0");
            Dispatcher.UIThread.RunJobs();
            Assert.True(viewport.TerrainBrush.Enabled);
        }

        [AvaloniaFact]
        public void BriefDetachWhileRedocking_DoesNotDropTheTool()
        {
            var viewport = new ViewportService();
            using var panelVm = new TerrainToolPanelViewModel(viewport, new TerrainToolState(), new CommandRegistry(), new UndoRedoHistory());
            var view = new TerrainToolPanelView { DataContext = panelVm };
            var hostA = new ContentControl { Content = view };
            var hostB = new ContentControl();
            var window = new Window { Content = new StackPanel { Children = { hostA, hostB } }, Width = 400, Height = 600 };
            window.Show();
            panelVm.SelectToolCommand.Execute("0");
            Assert.True(viewport.TerrainBrush.Enabled);

            // ドッキングの付け替え相当: 外して同じ tick のうちに別の場所へ付ける。
            hostA.Content = null;
            hostB.Content = view;
            Dispatcher.UIThread.RunJobs();
            Assert.True(viewport.TerrainBrush.Enabled);
        }

        [AvaloniaFact]
        public void BrushMask_IsATextureAssetField_NotAFilePath()
        {
            var viewport = new ViewportService();
            using var panelVm = new TerrainToolPanelViewModel(viewport, new TerrainToolState(), new CommandRegistry(), new UndoRedoHistory());
            panelVm.BrushDetails.Refresh();
            Assert.Null(typeof(TerrainBrushSettings).GetProperty("MaskPath"));
            System.Reflection.PropertyInfo mask = typeof(TerrainBrushSettings).GetProperty(nameof(TerrainBrushSettings.Mask))!;
            Assert.Equal(typeof(ZenEditor.Core.Assets.SoftAssetId<ZenEditor.Core.Assets.Texture2DAsset>), mask.PropertyType);
        }

        /// <summary>変更通知(INPC)を持たないプロジェクト設定(地形の属性表と同じ形)。</summary>
        [SettingsFile(SettingsFileType.PerProject, FileName = "PlainTest")]
        public sealed class PlainProjectSettings : ISettingsUIProvider
        {
            public string SettingsTitle => "Plain";
            public int Count { get; set; } = 1;
        }

        [AvaloniaFact]
        public void SettingsWithoutChangeNotification_AreSavedOnEachEdit_NotOnlyOnClose()
        {
            string dir = System.IO.Path.Combine(System.IO.Path.GetTempPath(), "zen-settings-" + System.Guid.NewGuid().ToString("N"));
            try
            {
                var config = new ConfigService(System.IO.Path.Combine(dir, "User.toml"), projectConfigDir: dir);
                var vm = new SettingsWindowViewModel(new[] { typeof(PlainProjectSettings) }, config, null, null, new PropertyEditorRegistry(),
                    windowTitle: "Game Settings");
                SettingsPageViewModel page = Assert.Single(vm.Pages);
                page.Detail.Rows.First(r => r.Handle != null).Handle!.SetInt(7);
                Dispatcher.UIThread.RunJobs();

                // 閉じる前に保存されている(読み手が開いている間も新しい値を使える)。
                Assert.Equal(7, new ConfigService(System.IO.Path.Combine(dir, "User.toml"), projectConfigDir: dir).Load<PlainProjectSettings>().Count);
                vm.Close();
            }
            finally
            {
                if (System.IO.Directory.Exists(dir))
                {
                    System.IO.Directory.Delete(dir, recursive: true);
                }
            }
        }

        private static IEnumerable<DetailRow> AllRows(IEnumerable<DetailRow> rows) =>
            rows.SelectMany(r => new[] { r }.Concat(AllRows(r.Children)));

        [AvaloniaFact]
        public void TerrainAttributes_AddedInTheDetailPanel_GetDistinctIds_ThatSurviveRename()
        {
            var settings = new ZenEditor.Terrain.TerrainAttributeSettings();
            settings.Attributes.Clear();
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(ZenEditor.Terrain.TerrainAttributeSettings));
            var details = new ZenEditor.DetailPanel.ViewModels.DetailPanelViewModel(null, schema.Registry, new SelectionService(), null,
                editors: new PropertyEditorRegistry());
            details.SetObject(schema.Root, new NativeTarget(settings));
            DetailRow Array() => AllRows(details.Rows).First(r => r.CanAdd);

            // 「要素を追加」を 2 回 → それぞれに名前とスロット(詳細パネルの編集 = 本番と同じ書き戻し)。
            Array().AddAction!.Invoke();
            Dispatcher.UIThread.RunJobs();
            Array().AddAction!.Invoke();
            Dispatcher.UIThread.RunJobs();
            void Set(int element, string header, System.Action<ZenEditor.DetailPanel.PropertyHandle> set)
            {
                set(AllRows(Array().Children[element].Children).First(r => r.Header == header && r.Handle != null).Handle!);
                Dispatcher.UIThread.RunJobs();
            }
            Set(0, "名前", h => h.SetString("A"));
            Set(1, "名前", h => h.SetString("B"));
            Set(1, "スロット", h => h.SetInt(1));

            Assert.Equal(2, settings.Attributes.Count);
            System.Guid a = settings.Attributes[0].Id, b = settings.Attributes[1].Id;
            Assert.NotEqual(a, b); // 同じ既定 ID をコピーしない
            Assert.NotEqual(ZenEditor.Terrain.TerrainAttribute.NameGuid(string.Empty), a);
            Assert.Empty(new ZenEditor.Terrain.TerrainAttributeTable { Attributes = settings.Attributes }.Validate());

            // 改名しても ID は変わらない。
            Set(0, "名前", h => h.SetString("C"));
            Assert.Equal("C", settings.Attributes[0].Name);
            Assert.Equal(a, settings.Attributes[0].Id);
        }

        [AvaloniaFact]
        public void TerrainAttributes_AreAProjectSettingsPage_InGameSettings()
        {
            // 属性の定義はほかのプロジェクト設定と同じ仕組み([SettingsFile(PerProject)] + ISettingsUIProvider)= ゲーム設定に出る。
            IReadOnlyList<System.Type> game = SettingsCatalog.Discover(SettingsScope.Game, typeof(ZenEditor.Terrain.TerrainAttributeSettings).Assembly);
            Assert.Contains(typeof(ZenEditor.Terrain.TerrainAttributeSettings), game);
            Assert.DoesNotContain(typeof(ZenEditor.Terrain.TerrainAttributeSettings),
                SettingsCatalog.Discover(SettingsScope.Editor, typeof(ZenEditor.Terrain.TerrainAttributeSettings).Assembly));
        }
    }
}
