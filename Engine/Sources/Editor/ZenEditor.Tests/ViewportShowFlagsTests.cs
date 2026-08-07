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
        public void ShowFlagItems_DoNotContainGizmoSpace()
        {
            // ギズモ軸空間(World/Local)は「表示」の意味ではないのでこのメニューに入れない。
            var vm = new ViewportViewModel(new ViewportService());
            Assert.DoesNotContain(vm.BuildShowFlagItems(), i => i.DisplayName.Contains("ローカル"));
        }
    }
}
