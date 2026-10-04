using System;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary><c>cas.gc</c> の headless 実装(AssetCasGarbageCollector へ委譲)。</summary>
    internal sealed class CasGcHandler : IOperationHandler<CasGcRequest, CasGcResponse>
    {
        public Task<CasGcResponse> HandleAsync(CasGcRequest request, OperationContext context)
        {
            string directory = Path.GetFullPath(request.Directory ?? Path.Combine(EditorPaths.CookCacheDir, "Cooked"));
            if (!Directory.Exists(directory))
            {
                throw new OperationException($"directory not found: {directory}");
            }
            AssetCasGarbageCollector.Result result = AssetCasGarbageCollector.Collect(
                directory, TimeSpan.FromMinutes(Math.Max(0, request.GraceMinutes)), request.DryRun);
            return Task.FromResult(new CasGcResponse(directory, request.DryRun, result.Blobs, result.Referenced, result.Pinned,
                result.KeptRecent, result.Deleted, result.DeletedBytes, result.LivePinJournals, result.StalePinsRemoved, result.PinsRead));
        }
    }
}
