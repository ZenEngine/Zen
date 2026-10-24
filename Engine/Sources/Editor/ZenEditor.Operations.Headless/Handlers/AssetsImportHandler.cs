using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>assets.import</c> の headless 実装(<see cref="IAssetImportService.ImportIntoAsync"/> の薄い皮。設定は台帳の前回値 or インポータ既定)。
    /// <c>--replace</c> で同じ名前のアセットがあれば <see cref="IAssetImportService.ReplaceInPlace"/>(同じ AssetId のまま差し替え)。
    /// 取り込みの警告(テクスチャが見つからない・運べなかったもの)は <see cref="ILogService"/> にしか出ないので、取り込みの間だけ
    /// 購読して応答の診断へ写す(<c>--json</c> だけを見る自動化からも見えるように)。
    /// </summary>
    internal sealed class AssetsImportHandler(IAssetImportService import, IContentMount mount, ILogService? log = null)
        : IOperationHandler<AssetsImportRequest, AssetsImportResponse>
    {
        public async Task<AssetsImportResponse> HandleAsync(AssetsImportRequest request, OperationContext context)
        {
            void Forward(LogEntry entry)
            {
                if (entry.Level >= LogLevel.Error)
                {
                    context.Error(entry.Message);
                }
                else if (entry.Level == LogLevel.Warning)
                {
                    context.Warning(entry.Message);
                }
            }
            if (log != null)
            {
                log.Added += Forward;
            }
            try
            {
                return await ImportAsync(request);
            }
            finally
            {
                if (log != null)
                {
                    log.Added -= Forward;
                }
            }
        }

        private async Task<AssetsImportResponse> ImportAsync(AssetsImportRequest request)
        {
            if (!File.Exists(request.File))
            {
                throw new OperationException($"Source file not found: {request.File}", OperationExitCode.InvalidArguments);
            }
            RequireFolder(mount, request.Folder);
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

        /// <summary>
        /// 取り込み先の仮想フォルダが実在するか。無いと取り込みの途中(マテリアルの書き出しなど)で原因と違うエラーになるので、先に弾く。
        /// マウントの外(解決できない仮想パス)は従来どおり取り込み側に任せる。
        /// </summary>
        internal static void RequireFolder(IContentMount mount, string folder)
        {
            if (mount.TryResolve(folder.TrimEnd('/'), out string real) && !Directory.Exists(real))
            {
                throw new OperationException($"Target folder does not exist: {folder}", OperationExitCode.InvalidArguments)
                    { Hint = $"Create the folder first ({real})." };
            }
        }
    }
}
