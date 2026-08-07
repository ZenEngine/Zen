using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.Mesh
{
    /// <summary>
    /// Mesh ドメイン(StaticMesh/SkinnedMesh/Skeleton/AnimClip 型 + FBX import + native cook 委譲)を
    /// 基盤へ自己登録するモジュール(Material/Texture と同格)。FBX import は Static/Skinned で共有するため
    /// 1 ドメインにまとめる。名前空間は <c>ZenEditor.Core.Assets</c> のまま(論理語彙)、アセンブリだけ分離。
    /// </summary>
    [Module(ModuleKind.Runtime)]
    public sealed class MeshModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, MeshContribution>();
            // シーンインポートのメッシュ組み立て役(最終 .znasset の所有者は C#)。
            services.AddSingleton<Core.Assets.ISceneMeshComposer, Core.Assets.MeshSourceComposer>();
            // コンテンツブラウザの StaticMesh/SkinnedMesh をアウトライナー/ビューポートへドロップして配置
            // (Transform + StaticMeshComponent、skinned は + SkinnedMeshComponent/AnimationComponent)。
            services.AddSingleton<Core.Services.ISceneAssetSpawner, MeshSceneSpawner>();
        }
    }
}
