using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>assets.import</c> の headless 実装(<see cref="IAssetImportService.ImportIntoAsync"/> の薄い皮。設定は台帳の前回値 or インポータ既定)。
    /// <c>--replace</c> で同じ名前のアセットがあれば <see cref="IAssetImportService.ReplaceInPlace"/>(同じ AssetId のまま差し替え)。
    /// </summary>
    internal sealed class AssetsImportHandler(IAssetImportService import, IContentMount mount)
        : IOperationHandler<AssetsImportRequest, AssetsImportResponse>
    {
        public async Task<AssetsImportResponse> HandleAsync(AssetsImportRequest request, OperationContext context)
        {
            if (!File.Exists(request.File))
            {
                throw new OperationException($"Source file not found: {request.File}", OperationExitCode.InvalidArguments);
            }
            string source = Path.GetFullPath(request.File);
            if (request.Replace)
            {
                // 取り込みが付ける名前(ソース名 + .znasset。禁止文字は置き換え)と同じ名前のアセットを探す。
                string assetVirtual = request.Folder.TrimEnd('/') + "/"
                    + AssetNaming.SanitizeFileName(Path.GetFileNameWithoutExtension(source) + AssetFile.Extension);
                if (mount.TryResolve(assetVirtual, out string assetReal) && File.Exists(assetReal))
                {
                    if (!import.ReplaceInPlace(assetReal, source, out string error))
                    {
                        throw new OperationException($"Replace failed for {assetVirtual}: {error}");
                    }
                    return new AssetsImportResponse(assetVirtual, request.File, Replaced: true);
                }
            }
            string? created = await import.ImportIntoAsync(request.Folder, source);
            if (created == null)
            {
                throw new OperationException($"Import failed for {request.File} (no importer, source error, or folder not writable).");
            }
            return new AssetsImportResponse(created, request.File);
        }
    }
}
