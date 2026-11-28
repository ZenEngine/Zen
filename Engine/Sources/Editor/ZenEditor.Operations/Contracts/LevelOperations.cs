using System.Collections.Generic;

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen level import-scene &lt;SourceFile&gt; &lt;Folder&gt; [--name PL_X] [--replace] [--meters-per-unit S] [--no-environment]
    /// [--mesh-names-from-mesh]</c> —
    /// シーンファイル(.gltf/.glb/.fbx)を取り込み、1 つのレベルに組み立てて保存する(エディタの Import Into Level と同じ経路 +
    /// 標準の環境)。生成物は <c>&lt;Folder&gt;/&lt;baseName&gt;/</c>(操作の専有物)、レベルは <c>&lt;Folder&gt;/&lt;name&gt;.znasset</c>。
    /// 既存があれば失敗(<c>--replace</c> で作り直す。レベルの AssetId は引き継ぐ)。Docs/Design/GltfFeatureTests.md §4。
    /// </summary>
    [Operation("level.import-scene", Description = "Import a scene file (.gltf/.glb/.fbx) and build a level from it (with the standard environment)",
        Target = OperationTarget.Headless, TimeoutSeconds = 900, RunsInCallerProcess = true)]
    public sealed record LevelImportSceneRequest : IOperationRequest<LevelImportSceneResponse>
    {
        [Argument(Description = "Absolute path of the source scene file")]
        public string SourceFile { get; init; } = string.Empty;

        [Argument(Description = "Target virtual folder (e.g. /Game/GltfFeatureTests)")]
        public string Folder { get; init; } = string.Empty;

        [Option("name", Description = "Level asset name without extension (default: PL_<source base name>)")]
        public string? Name { get; init; }

        [Option("replace", Description = "Rebuild the generated folder and the level if they exist (keeps the level's asset id)")]
        public bool Replace { get; init; }

        [Option("meters-per-unit", Description = "glTF only: meters per source unit applied to the geometry before cooking (for tiny models; default 1)")]
        public double MetersPerUnit { get; init; } = 1.0;

        [Option("no-environment", Description = "Do not add the standard environment (sun + sky atmosphere)")]
        public bool NoEnvironment { get; init; }

        [Option("mesh-names-from-mesh", Description = "Name mesh assets after the source mesh name instead of the first node that uses it (for scenes where many nodes share a mesh)")]
        public bool MeshNamesFromMesh { get; init; }
    }

    public sealed record LevelImportSceneResponse(
        string LevelPath, string AssetFolder, string LevelAssetId, int Meshes, int Materials, int Entities,
        IReadOnlyList<string> KnownGaps) : IHasSummary
    {
        public string Summary =>
            $"Built {LevelPath} (meshes={Meshes} materials={Materials} entities={Entities} knownGaps={KnownGaps.Count})";
    }
}
