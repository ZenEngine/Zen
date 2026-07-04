using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Material.Cook;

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
                // .material → 固定 GpuMaterial 中間形式(CookedMaterialV1)へ cook(MVP)。
                Cooker = new MaterialCooker(_types),
                // ランタイム(ResMaterial)はソース(グラフ payload)を読めない → cook 出力を登録する。
                RuntimeUsesCookedOutput = true,
            });
        }
    }
}
