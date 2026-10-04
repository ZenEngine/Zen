using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary><c>assets.import</c> の headless 実装(<see cref="IAssetImportService.ImportIntoAsync"/> の薄い皮。設定は台帳の前回値 or インポータ既定)。</summary>
    internal sealed class AssetsImportHandler(IAssetImportService import)
        : IOperationHandler<AssetsImportRequest, AssetsImportResponse>
    {
        public async Task<AssetsImportResponse> HandleAsync(AssetsImportRequest request, OperationContext context)
        {
            if (!File.Exists(request.File))
            {
                throw new OperationException($"Source file not found: {request.File}", OperationExitCode.InvalidArguments);
            }
            string? created = await import.ImportIntoAsync(request.Folder, Path.GetFullPath(request.File));
            if (created == null)
            {
                throw new OperationException($"Import failed for {request.File} (no importer, source error, or folder not writable).");
            }
            return new AssetsImportResponse(created, request.File);
        }
    }
}
