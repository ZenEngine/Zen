using System.Collections.Generic;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Mesh;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>migrate-animation-sources</c> の headless 実装。起動時移行(SkeletonAnimSourceMigration)と同じ実体
    /// (<see cref="AnimationSourceMigration"/>)を、初回スキャン済みの索引に対して走らせる。
    /// </summary>
    internal sealed class MigrateAnimationSourcesHandler(
        IContentStore content, IAssetRegistry registry, IContentMount mount, AssetSerializer serializer,
        ISceneAnimationComposer? composer = null, AnimClipSkeletonBackfill? backfill = null)
        : IOperationHandler<MigrateAnimationSourcesRequest, MigrateAnimationSourcesResponse>
    {
        public async Task<MigrateAnimationSourcesResponse> HandleAsync(MigrateAnimationSourcesRequest request, OperationContext context)
        {
            if (composer == null)
            {
                throw new OperationException("Mesh module is not loaded (no ISceneAnimationComposer).");
            }
            await content.ScanAsync();
            (int migrated, IReadOnlyList<string> failed) = AnimationSourceMigration.Run(registry, mount, composer);
            foreach (string failure in failed)
            {
                context.Warning($"migration failed: {failure}");
            }
            // 移行の後に参照の補完: クリップ→骨格 / 骨格→見た目メッシュ。貢献(AnimClipSkeletonBackfill)が初回スキャンの
            // 通知で既に走っていればその結果を報告し(二重実行すると「済み」で 0 件に見える)、無ければここで走らせる。
            AnimClipSkeletonBackfillRunner.Result links = backfill?.LastResult
                ?? AnimClipSkeletonBackfillRunner.Run(registry, mount, serializer);
            return new MigrateAnimationSourcesResponse(migrated, failed, links.ClipsBound, links.PreviewMeshesBound, links.Unresolved);
        }
    }
}
