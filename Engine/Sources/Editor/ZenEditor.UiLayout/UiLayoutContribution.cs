using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.UiLayout
{
    /// <summary>UiLayout の型/importer をレジストリへ登録する(Contribute 時・Material/Texture/Mesh と同型)。</summary>
    internal sealed class UiLayoutContribution : IModuleContribution
    {
        private readonly IAssetTypeRegistry _types;
        private readonly IAssetImporterRegistry _importers;

        public UiLayoutContribution(IAssetTypeRegistry types, IAssetImporterRegistry importers)
        {
            _types = types;
            _importers = importers;
        }

        public void Contribute()
        {
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(UiLayoutAsset),
                DisplayName = "UI Layout",
                AccentColor = "#E6C34A",
                Factory = new UiLayoutFactory(),
                // cook = オーサリング JSON → タグ付きバイナリ(Zen-UiLayoutCookHost.dll へ P/Invoke)。
                Cooker = new UiLayoutCooker(_types),
                // ランタイム(ResUiLayout)は JSON を読まない。cook 出力(パース不要)を登録する。
                RuntimeUsesCookedOutput = true,
            });
            _importers.RegisterImporter(new UiLayoutImporter());
        }
    }
}
