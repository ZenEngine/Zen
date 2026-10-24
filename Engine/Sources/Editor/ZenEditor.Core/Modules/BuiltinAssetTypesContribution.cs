using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Modules
{
    /// <summary>
    /// 基盤に残る built-in 型をレジストリへ登録する(Contribute 時)。Texture/Mesh/UiLayout/Material は
    /// 独立ドメインプロジェクトへ抽出済みなので、ここに残るのは Scene/Level(Prefab が拡張する土台)のみ。
    /// </summary>
    internal sealed class BuiltinAssetTypesContribution : IModuleContribution
    {
        private readonly IAssetTypeRegistry _types;

        public BuiltinAssetTypesContribution(IAssetTypeRegistry types)
        {
            _types = types;
        }

        public void Contribute()
        {
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(LevelAsset),
                DisplayName = "Level",
                AccentColor = "#C9A13B",
                Factory = new LevelFactory(),
            });
        }
    }
}
