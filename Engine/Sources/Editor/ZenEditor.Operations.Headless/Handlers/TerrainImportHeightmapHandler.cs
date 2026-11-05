using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>terrain.import-heightmap</c>: 既存の Terrain へハイトマップ(と任意でマテリアル ID マップ)を取り込んで保存する
    /// (読む → 取り込む → 確定。エディタでは開いている実体へ当てる)。
    /// </summary>
    internal sealed class TerrainImportHeightmapHandler(AssetEditing editing)
        : IOperationHandler<TerrainImportHeightmapRequest, TerrainImportHeightmapResponse>
    {
        public async Task<TerrainImportHeightmapResponse> HandleAsync(TerrainImportHeightmapRequest request, OperationContext context)
        {
            if (!File.Exists(request.File))
            {
                throw new OperationException($"Heightmap file not found: {request.File}", OperationExitCode.InvalidArguments);
            }
            if (!string.IsNullOrEmpty(request.MaterialIds) && !File.Exists(request.MaterialIds))
            {
                throw new OperationException($"Material ID map not found: {request.MaterialIds}", OperationExitCode.InvalidArguments);
            }
            AssetEdit<TerrainAsset> edit = await editing.OpenAsync<TerrainAsset>(request.AssetPath, TerrainOpsShared.Open, context.Cancellation).ConfigureAwait(true);
            TerrainAsset terrain = edit.Asset;
            string? error = TerrainSourceImport.ApplyHeightmapFile(terrain, request.File);
            if (error != null)
            {
                throw new OperationException(error); // 失敗時は何も書き換えていない(ApplyHeightmapFile の契約)
            }
            if (!string.IsNullOrEmpty(request.MaterialIds))
            {
                error = TerrainSourceImport.ApplyMaterialIdFile(terrain, request.MaterialIds);
            }
            if (error == null)
            {
                if (request.HeightScale is { } scale)
                {
                    terrain.HeightScale = (float)scale;
                }
                if (request.HeightOffset is { } offset)
                {
                    terrain.HeightOffset = (float)offset;
                }
            }
            // ハイトマップは既に入っている。ID マップで失敗しても、開いている実体(エディタ)を黙って食い違わせないために
            // 「未保存の変更」として確定してから失敗を返す(ヘッドレスは保存しない = ファイルは元のまま)。
            await edit.CommitAsync(new AssetCommit("Import Terrain Heightmap (operation)") { Save = error == null }, context.Cancellation).ConfigureAwait(true);
            if (error != null)
            {
                throw new OperationException(error) { Hint = "The heightmap was applied but the material ID map failed; the asset was not saved." };
            }
            return new TerrainImportHeightmapResponse(
                request.AssetPath, terrain.SourceFormat.ToString(), terrain.SourceWidth, terrain.SourceHeight);
        }
    }
}
