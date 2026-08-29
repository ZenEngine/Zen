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
                // cook 不要: Fbx2Asset の出力(product blob)がそのままランタイム形式。
            });
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(AnimClipAsset),
                DisplayName = "Anim Clip",
                AccentColor = "#E0559A",
                // cook 不要: 同上(固定レートベイク済み。圧縮を入れる段で cooker を足す)。
            });

            // FBX import は Static/Skinned/Skeleton/Anim を per-node に出す(このドメインが所有)。
            _importers.RegisterImporter(new FbxMeshImporter());

            // glTF import は同じシーン契約(scene.json + geometry artifact)を Zen-Gltf2Asset.exe で出す。
            _importers.RegisterImporter(new GltfMeshImporter());
        }
    }
}
