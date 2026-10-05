using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Material.Cook;

namespace ZenEditor.Material
{
    // LinearColor の wire 符号化は first-class(Wire.Float4)へ昇格済み — 旧 adapter(Wire.Bytes 16B)は
    // FieldTaggedSerializer 側の互換読みが吸収する(再保存で新タグへ移行)。

    /// <summary>
    /// Material 型(.material)を中央レジストリへ自己登録する貢献。factory 付きなので "New Asset" に出る。
    /// 純ドメイン層(Core 依存だけ・UI/AssetTools 非依存)で完結する。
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
                AccentColor = "#3FBF6B",
                Factory = new MaterialFactory(),
                // .material → 固定 GpuMaterial 中間形式(CookedMaterialV1)へ cook(MVP)。
                Cooker = new MaterialCooker(_types),
                // ランタイム(ResMaterial)はソース(グラフ payload)を読めない → cook 出力を登録する。
                RuntimeUsesCookedOutput = true,
            });

            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(MaterialParameterCollectionAsset),
                DisplayName = "Material Parameter Collection",
                AccentColor = "#7FBF3F",
                Factory = new MaterialParameterCollectionFactory(),
                Cooker = new MaterialParameterCollectionCooker(_types),
                // ランタイム(ResMaterialParameterCollection)は cook 出力(ZPRB)だけを読む。
                RuntimeUsesCookedOutput = true,
            });

            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(SubsurfaceProfileAsset),
                DisplayName = "Subsurface Profile",
                AccentColor = "#E08A7A",
                Factory = new SubsurfaceProfileFactory(),
                Cooker = new SubsurfaceProfileCooker(_types),
                // ランタイム(ResSubsurfaceProfile)は cook 出力(ZPRB)だけを読む。
                RuntimeUsesCookedOutput = true,
                // ランタイムの表はシーンごとに 256 枠(枠 0 = 既定)= 資産は 255 個まで(SubsurfaceScattering.md §8.1。
                // C++ SubsurfaceProfileTable::kCapacity - 1)。超えたら cook が失敗する。
                MaxAssetsPerProject = SubsurfaceProfileAsset.MaxAssetsPerProject,
            });

            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(MaterialInstanceAsset),
                DisplayName = "Material Instance",
                AccentColor = "#2E8F50",
                Factory = new MaterialInstanceFactory(),
                Cooker = new MaterialInstanceCooker(_types),
                // cook 産物は親と同じ 'MATL' product(自己完結)。ソース('MATI')はランタイムが読めない。
                RuntimeUsesCookedOutput = true,
            });
        }
    }
}
