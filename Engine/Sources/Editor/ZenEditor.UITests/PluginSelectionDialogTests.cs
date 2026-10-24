using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.App.Plugins;
using ZenEditor.Core.Plugins;

namespace ZenEditor.UITests
{
    /// <summary>プラグインの依存の確認ダイアログ(Docs/Design/Plugins.md §3)の選択肢。</summary>
    public class PluginSelectionDialogTests
    {
        [AvaloniaFact]
        public void RequiredByPlugin_OffersEnableDisableAndCancel()
        {
            var dependency = new DisabledPluginDependency("XeSS", "XessUpscaler", RequiredByPlugin: true, "Ocean", "OceanRuntime");

            PluginSelectionDialog dialog = PluginSelectionDialog.CreateDependencyDialog(dependency);

            Assert.Equal(new[] { "Ocean を有効にする", "XeSS を無効にする", "キャンセル" },
                dialog.Buttons.Select(static b => b.Content as string));
            Assert.True(dialog.Buttons[0].IsDefault);  // Enter = 依存先を有効にする
            Assert.True(dialog.Buttons[^1].IsCancel);   // Esc / × = 何も変えない
        }

        /// <summary>依存元が本体のモジュール(テスト exe 等)なら、無効にできる「プラグイン」は無い。</summary>
        [AvaloniaFact]
        public void RequiredByEngineModule_HasNoDisableChoice()
        {
            var dependency = new DisabledPluginDependency("RendererTests", "RendererTests", RequiredByPlugin: false, "XeSS", "XessUpscaler");

            PluginSelectionDialog dialog = PluginSelectionDialog.CreateDependencyDialog(dependency);

            Assert.Equal(new[] { "XeSS を有効にする", "キャンセル" }, dialog.Buttons.Select(static b => b.Content as string));
        }
    }
}
