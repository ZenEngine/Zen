using System.Diagnostics;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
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
            ICommandRegistry commands = host.Commands;
            IKeymap keymap = host.Keymap;
            IMenuService menus = host.Menus;

            // プラグインがアセット型/インポータ/作成器を追加する。レジストリは可変シングルトンなので
            // host.Services 経由で登録すればよい。インポータを足すと D&D も自動でその拡張子に効く。
            var assets = host.Services.GetRequiredService<IAssetTypeRegistry>();
            var importers = host.Services.GetRequiredService<IAssetImporterRegistry>();
            assets.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(SampleTextAsset),
                DisplayName = "Sample Text",
                Factory = new SampleTextFactory(),
            });
            importers.RegisterImporter(new SampleTextImporter());

            // コマンドを登録（メニュー/ショートカット共通の実体）。
            commands.Register(new CommandDescriptor
            {
                Id = "Sample.Action", Title = "Sample Action", Category = "Tools",
                Execute = _ => Debug.WriteLine("[SamplePlugin] Sample Action invoked"),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "Sample.LogSelection", Title = "Sample: Log Selection", Category = "Tools",
                Execute = ctx => Debug.WriteLine($"[SamplePlugin] Selection count = {ctx.Selection.Count}"),
            });

            // プラグインが「推奨ショートカット」を申告（既定層。ユーザーが上書き可能）。
            keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl | ModKeys.Alt, "S"), CommandId = "Sample.Action" });

            // MainMenu に「Tools」サブメニューを追加し、その中に項目を足す。
            menus.Menu(MenuIds.MainMenu).Section("Plugins")
                .AddSubMenu("Tools", "MainMenu/Tools", "Tools", order: 500);
            menus.Menu("MainMenu/Tools").Label("Tools").Section()
                .Add("Sample.Action");

            // アウトライナーの右クリックメニューを拡張（本体の "Edit" とは別セクション）。
            menus.Menu(MenuIds.OutlinerContextMenu).Section("Plugins")
                .Add("Sample.LogSelection", order: 100);
        }
    }
}
