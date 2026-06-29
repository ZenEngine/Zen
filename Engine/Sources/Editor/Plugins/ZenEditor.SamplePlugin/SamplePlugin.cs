using System.Diagnostics;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;

namespace ZenEditor.SamplePlugin
{
    /// <summary>
    /// MenuBar とアウトライナー右クリックを拡張するサンプルプラグイン。
    /// Plugins/ フォルダに置くだけでエディタが起動時に <see cref="IModule"/> として読み込む。
    /// 実体の配線は <see cref="SampleContribution"/>(ctor 注入)で行う。
    /// </summary>
    public sealed class SamplePlugin : IModule
    {
        public string Name => "Sample Plugin";

        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, SampleContribution>();
        }
    }

    /// <summary>サンプルのコマンド/ショートカット/メニュー/アセット型を登録する貢献。</summary>
    internal sealed class SampleContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IMenuService _menus;
        private readonly IAssetTypeRegistry _assetTypes;
        private readonly IAssetImporterRegistry _importers;

        public SampleContribution(
            ICommandRegistry commands,
            IKeymap keymap,
            IMenuService menus,
            IAssetTypeRegistry assetTypes,
            IAssetImporterRegistry importers)
        {
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
            _assetTypes = assetTypes;
            _importers = importers;
        }

        public void Contribute()
        {
            // プラグインがアセット型/インポータ/作成器を追加する。レジストリは可変シングルトン。
            // インポータを足すと D&D も自動でその拡張子に効く。
            _assetTypes.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(SampleTextAsset),
                DisplayName = "Sample Text",
                Factory = new SampleTextFactory(),
            });
            _importers.RegisterImporter(new SampleTextImporter());

            // コマンドを登録（メニュー/ショートカット共通の実体）。
            _commands.Register(new CommandDescriptor
            {
                Id = "Sample.Action",
                Title = "Sample Action",
                Category = "Tools",
                Execute = _ => Debug.WriteLine("[SamplePlugin] Sample Action invoked"),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Sample.LogSelection",
                Title = "Sample: Log Selection",
                Category = "Tools",
                Execute = ctx => Debug.WriteLine($"[SamplePlugin] Selection count = {ctx.Selection.Count}"),
            });

            // プラグインが「推奨ショートカット」を申告（既定層。ユーザーが上書き可能）。
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl | ModKeys.Alt, "S"), CommandId = "Sample.Action" });

            // MainMenu に「Tools」サブメニューを追加し、その中に項目を足す。
            _menus.Menu(MenuIds.MainMenu).Section("Plugins")
                .AddSubMenu("Tools", "MainMenu/Tools", "Tools", order: 500);
            _menus.Menu("MainMenu/Tools").Label("Tools").Section()
                .Add("Sample.Action");

            // アウトライナーの右クリックメニューを拡張（本体の "Edit" とは別セクション）。
            _menus.Menu(MenuIds.OutlinerContextMenu).Section("Plugins")
                .Add("Sample.LogSelection", order: 100);
        }
    }
}
