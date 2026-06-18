using System.Diagnostics;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Extensibility;

namespace ZenEditor.SamplePlugin
{
    /// <summary>
    /// MenuBar とアウトライナー右クリックを拡張するサンプルプラグイン。
    /// Plugins/ フォルダに置くだけでエディタが起動時に読み込む。
    /// </summary>
    public sealed class SamplePlugin : IEditorPlugin
    {
        public string Name => "Sample Plugin";

        public void RegisterServices(IServiceCollection services)
        {
            // このサンプルでは追加サービスなし。
        }

        public void Initialize(IEditorHost host)
        {
            IMenuService menus = host.Menus;

            // MainMenu に「Tools」サブメニューを追加し、その中に項目を足す。
            menus.RegisterMenu("MainMenu/Tools", "Tools");
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry
            {
                Id = "Tools",
                Label = "Tools",
                Section = "Plugins",
                Order = 500,
                SubMenuId = "MainMenu/Tools",
            });
            menus.AddItem("MainMenu/Tools", new MenuItemEntry
            {
                Id = "Sample.Action",
                Label = "Sample Action",
                Execute = _ => Debug.WriteLine("[SamplePlugin] Sample Action invoked"),
            });

            // アウトライナーの右クリックメニューを拡張。
            menus.AddItem(MenuIds.OutlinerContextMenu, new MenuItemEntry
            {
                Id = "Sample.LogSelection",
                Label = "Sample: Log Selection",
                Section = "Plugins",
                Order = 100,
                Execute = ctx => Debug.WriteLine($"[SamplePlugin] Selection count = {ctx.Selection.Count}"),
            });
        }
    }
}
