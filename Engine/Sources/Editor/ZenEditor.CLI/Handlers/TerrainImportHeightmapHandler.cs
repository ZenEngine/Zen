using System;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.CLI.Handlers
{
    /// <summary><c>terrain.import-heightmap</c> の headless 実装(AssetManager 不使用: 読む→取り込む→同一 id で書き戻す)。</summary>
    internal sealed class TerrainImportHeightmapHandler(IContentMount mount, AssetSerializer serializer)
        : IOperationHandler<TerrainImportHeightmapRequest, TerrainImportHeightmapResponse>
    {
        public Task<TerrainImportHeightmapResponse> HandleAsync(TerrainImportHeightmapRequest request, OperationContext context)
        {
            if (!mount.TryResolve(request.AssetPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                throw new OperationException($"Terrain asset not found: {request.AssetPath}");
            }
            if (serializer.Read(real) is not TerrainAsset terrain)
            {
                throw new OperationException($"Not a Terrain asset: {request.AssetPath}");
            }
            if (!File.Exists(request.File))
            {
                throw new OperationException($"Heightmap file not found: {request.File}");
            }
            string? error = TerrainSourceImport.ApplyHeightmapFile(terrain, request.File);
            if (error != null)
            {
                throw new OperationException(error);
            }
            if (!string.IsNullOrEmpty(request.MaterialIds))
            {
                error = TerrainSourceImport.ApplyMaterialIdFile(terrain, request.MaterialIds);
                if (error != null)
                {
                    throw new OperationException(error);
                }
            }
            if (request.HeightScale is { } scale)
            {
                terrain.HeightScale = (float)scale;
            }
            if (request.HeightOffset is { } offset)
            {
                terrain.HeightOffset = (float)offset;
            }
            File.WriteAllBytes(real, serializer.Write(terrain, header.AssetId, header.EditorMetadata));
            return Task.FromResult(new TerrainImportHeightmapResponse(
                request.AssetPath, terrain.SourceFormat.ToString(), terrain.SourceWidth, terrain.SourceHeight));
        }
    }
}
