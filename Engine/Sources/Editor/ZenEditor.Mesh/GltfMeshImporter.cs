using System;
using System.Collections.Generic;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// glTF (.gltf/.glb) を StaticMesh(.znasset)へインポートする外部インポータ。tinygltf 依存は
    /// native の <c>Zen-Gltf2Asset.exe</c> に隔離されているため、ここでは exe を起動して
    /// geometry artifact + scene.json を生成させ、ドライバ(<see cref="AssetImportService"/>)と
    /// <see cref="ISceneAssetPipeline"/> が FBX と同じ経路で合成する(パイプラインは形式非依存)。
    /// </summary>
    public sealed class GltfMeshImporter : IExternalAssetImporter
    {
        private const string ToolExe = "Zen-Gltf2Asset.exe";

        public int Priority => 0;

        public bool CanImport(string fileExtension) =>
            string.Equals(fileExtension, ".gltf", StringComparison.OrdinalIgnoreCase)
            || string.Equals(fileExtension, ".glb", StringComparison.OrdinalIgnoreCase);

        public object? CreateDefaultOptions() => new GltfImportOptions();

        public ExternalImportCommand BuildCommand(AssetImportContext context)
        {
            // 見つからなければ名前のみ渡す(ドライバが存在チェックで失敗報告する)。
            string exe = EngineTools.ResolveTool(ToolExe) ?? ToolExe;

            // 出力は temp の一意ディレクトリ。ツールはメッシュごとに geometry blob を生成し、
            // ドライバがディレクトリ内の生成物を対象フォルダへ採用する(FBX と同じ契約)。
            string outputDir = Path.Combine(
                Path.GetTempPath(), "ZenGltfImport",
                Path.GetFileNameWithoutExtension(context.SourcePath) + "_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(outputDir);

            string workingDir = Path.GetDirectoryName(exe) ?? ".";
            var arguments = new List<string> { context.SourcePath, outputDir };
            if (context.Options is GltfImportOptions { MetersPerUnit: > 0 and not 1.0 } options)
            {
                arguments.Add("--unit-scale=" + options.MetersPerUnit.ToString("R", System.Globalization.CultureInfo.InvariantCulture));
            }
            return new ExternalImportCommand(
                exe,
                arguments.ToArray(),
                workingDir,
                outputDir,
                TimeSpan.FromMinutes(5));
        }
    }
}
