using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.Mesh
{
    /// <summary>Mesh の型/importer をレジストリへ登録する(Contribute 時・Material/Texture と同型)。</summary>
    internal sealed class MeshContribution : IModuleContribution
    {
        private readonly IAssetTypeRegistry _types;
        private readonly IAssetImporterRegistry _importers;

        public MeshContribution(IAssetTypeRegistry types, IAssetImporterRegistry importers)
        {
            _types = types;
            _importers = importers;
        }

        public void Contribute()
        {
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(StaticMeshAsset),
                DisplayName = "Static Mesh",
                AccentColor = "#2FA8D5",
                // cook は Zen-MeshCookHost.dll(C++ MeshCook)へ P/Invoke で委譲。
                Cooker = new StaticMeshCooker(_types),
                RuntimeUsesCookedOutput = true,
            });
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(SkinnedMeshAsset),
                DisplayName = "Skinned Mesh",
                AccentColor = "#7A5FD0",
                // cook = メッシュレット/LOD 生成(Zen-MeshCookHost.dll の ZenCookSkinnedMesh)。
                Cooker = new SkinnedMeshCooker(_types),
                RuntimeUsesCookedOutput = true,
            });
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(SkeletonAsset),
                DisplayName = "Skeleton",
                AccentColor = "#D06BC4",
                // source(C#: 編集プロパティ+bulk Joints 'ZSKA')→ cook(MeshCookHost)→ product。三態モデル。
                Cooker = new SkeletonCooker(),
                RuntimeUsesCookedOutput = true,
            });
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(AnimClipAsset),
                DisplayName = "Anim Clip",
                AccentColor = "#E0559A",
                // 同上(bulk Tracks 'ZANA')。ルートモーション抽出/将来の圧縮(ACL)はこのクッカー。
                Cooker = new AnimClipCooker(_types),
                RuntimeUsesCookedOutput = true,
            });

            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(AnimBlendSpaceAsset),
                DisplayName = "Anim Blend Space",
                AccentColor = "#E07A55",
                // 座標付きのクリップの集合(Docs/Design/AnimBlendSpace.md)。factory 付き = "New Asset" に出る。
                Factory = new AnimBlendSpaceFactory(),
                Cooker = new AnimBlendSpaceCooker(_types),
                RuntimeUsesCookedOutput = true,
            });

            // FBX import は Static/Skinned/Skeleton/Anim を per-node に出す(このドメインが所有)。
            _importers.RegisterImporter(new FbxMeshImporter());

            // glTF import は同じシーン契約(scene.json + geometry artifact)を Zen-Gltf2Asset.exe で出す。
            _importers.RegisterImporter(new GltfMeshImporter());
        }
    }
}
