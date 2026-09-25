using System;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.App.Operations
{
    /// <summary>
    /// <c>assets.open</c>: コンテンツブラウザのダブルクリックと同じ要求(仮想パス・AssetId・CLR 型)を組み立てて
    /// <see cref="IAssetEditorService"/> へ渡す。どのエディタが開くかはサービスの振り分けが決める(ここは知らない)。
    /// </summary>
    internal sealed class AssetOpenHandler(IAssetEditorService editors, IContentMount mount, IAssetTypeRegistry types)
        : IOperationHandler<AssetsOpenRequest, AssetsOpenResponse>
    {
        public async Task<AssetsOpenResponse> HandleAsync(AssetsOpenRequest request, OperationContext context)
        {
            if (!mount.TryResolve(request.AssetPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real))
            {
                throw new OperationException($"Asset not found: {request.AssetPath}", OperationExitCode.InvalidArguments);
            }
            AssetId id = AssetId.Empty;
            Type? type = null;
            if (AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                id = header.AssetId;
                types.TryGetTypeByWireId(header.AssetTypeId, out type);
            }
            var editorRequest = new AssetEditorRequest
            {
                VirtualPath = request.AssetPath,
                AssetId = id,
                Extension = Path.GetExtension(request.AssetPath).ToLowerInvariant(),
                AssetType = type,
            };
            if (!editors.CanOpen(editorRequest))
            {
                throw new OperationException($"No editor can open {request.AssetPath}.");
            }
            await editors.OpenAssetAsync(editorRequest);
            return new AssetsOpenResponse(request.AssetPath, id.ToString(), type?.Name);
        }
    }
}
