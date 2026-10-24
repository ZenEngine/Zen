using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary><c>reimport-scene</c> の headless 実装(<see cref="IAssetImportService.ReimportSceneInPlaceAsync"/> の薄い皮)。</summary>
    internal sealed class ReimportSceneHandler(IAssetImportService import)
        : IOperationHandler<ReimportSceneRequest, ReimportSceneResponse>
    {
        public async Task<ReimportSceneResponse> HandleAsync(ReimportSceneRequest request, OperationContext context)
        {
            string into = request.Into ?? throw new OperationException("--into <virtualFolder> is required.", OperationExitCode.InvalidArguments);

            SceneReimportResult? result = await import.ReimportSceneInPlaceAsync(into, request.SourcePath);
            if (result == null)
            {
                throw new OperationException($"Reimport failed for {request.SourcePath} (importer/source/tool error).");
            }
            foreach (string unmatched in result.Unmatched)
            {
                context.Warning($"unmatched (stays on old format): {unmatched}");
            }
            return new ReimportSceneResponse(into, result.Overwritten, result.SkippedMigrated, result.AdoptedNew, result.Unmatched);
        }
    }
}
