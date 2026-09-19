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
            // FBX/glTF シーンの合成(マテリアル復元+メッシュ組み立て)。App ではなくここに置く —
            // ヘッドレス(CLI/CI)でも skinned mesh が組まれる必要があるため。
            services.AddSingleton<Core.Assets.ISceneAssetPipeline, Core.Assets.SceneAssetPipeline>();
            // Skeleton/AnimClip の最終アセット組み立て(authoring artifact → C# source)。import が境界越しに使う+起動時移行。
            services.AddSingleton<Core.Assets.ISceneAnimationComposer, SceneAnimationComposer>();
            services.AddSingleton<IModuleContribution, SkeletonAnimSourceMigration>();
            // 移行の後(同じ契機・登録順)に骨格/見た目メッシュ参照を補完。実体も公開(CLI の migrate ハンドラが結果を報告に使う)。
            services.AddSingleton<AnimClipSkeletonBackfill>();
            services.AddSingleton<IModuleContribution>(sp => sp.GetRequiredService<AnimClipSkeletonBackfill>());
            services.AddSingleton<AnimationPreviewResolver>(); // アニメ表示の骨格/見た目メッシュ解決(プレビュー窓/サムネイル共用)
        }
    }
}
