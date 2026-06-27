using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.Material
{
    /// <summary>
    /// Material 型(.material)を中央レジストリへ自己登録する貢献。factory 付きなので "New Asset" に出る。
    /// 純ドメイン層(Core 依存だけ・Extensibility 非依存)で完結する。
    /// </summary>
    public sealed class MaterialContribution : IModuleContribution
    {
        private readonly IAssetTypeRegistry _types;

        public MaterialContribution(IAssetTypeRegistry types) => _types = types;

        public void Contribute()
        {
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(MaterialAsset),
                DisplayName = "Material",
                Factory = new MaterialFactory(),
            });
        }
    }
}
