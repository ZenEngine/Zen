namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen terrain.import-heightmap &lt;assetPath&gt; &lt;file&gt; [--material-ids &lt;png&gt;]</c> —
    /// 既存の Terrain アセットへハイトマップ(.exr/.png/.r16)とマテリアル ID マップ(PNG)を取り込んで保存する。
    /// エディタの「Import Heightmap…」と同じ実装(TerrainSourceImport)。
    /// </summary>
    [Operation("terrain.import-heightmap", Description = "Import a heightmap (.exr/.png/.r16) into an existing Terrain asset",
        Target = OperationTarget.Headless, TimeoutSeconds = 120)]
    public sealed record TerrainImportHeightmapRequest : IOperationRequest<TerrainImportHeightmapResponse>
    {
        [Argument(Description = "Virtual path of the Terrain asset (create it first with New Asset → Terrain)")]
        public string AssetPath { get; init; } = string.Empty;

        [Argument(Description = "Heightmap file (.exr float / .png 16-bit / .r16 raw)")]
        public string File { get; init; } = string.Empty;

        [Option("material-ids", Description = "Optional material ID map (PNG, same size as the heightmap)")]
        public string? MaterialIds { get; init; }
    }

    public sealed record TerrainImportHeightmapResponse(string AssetPath, string Format, int Width, int Height) : IHasSummary
    {
        public string Summary => $"Imported heightmap into {AssetPath}: {Format} {Width}x{Height}";
    }
}
