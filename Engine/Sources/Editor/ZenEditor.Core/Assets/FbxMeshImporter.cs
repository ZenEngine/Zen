using System;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// FBX を StaticMesh(.znasset)へインポートする外部インポータ。FBX SDK 依存は native の
    /// <c>Zen-Fbx2Asset.exe</c> に隔離されているため、ここでは exe を起動して .znasset を生成させ、
    /// ドライバ(<see cref="AssetImportService"/>)が生成物を対象フォルダへ採用する
    /// (payload/bulk は native フォーマット。C# で再シリアライズしない)。
    /// </summary>
    public sealed class FbxMeshImporter : IExternalAssetImporter
    {
        private const string ToolExe = "Zen-Fbx2Asset.exe";

        public int Priority => 0;

        public bool CanImport(string fileExtension) =>
            string.Equals(fileExtension, ".fbx", StringComparison.OrdinalIgnoreCase);

        public object? CreateDefaultOptions() => null;

        public ExternalImportCommand BuildCommand(AssetImportContext context)
        {
            // 見つからなければ名前のみ渡す(ドライバが存在チェックで失敗報告する)。
            string exe = EngineTools.ResolveTool(ToolExe) ?? ToolExe;

            // 出力(= manifest)は temp に出し、ドライバが対象フォルダへ採用する。
            // 一意名にして、同一 FBX の連続/同時インポートでも一時ファイルが衝突しないようにする。
            string outputDir = Path.Combine(Path.GetTempPath(), "ZenFbxImport");
            Directory.CreateDirectory(outputDir);
            string output = Path.Combine(
                outputDir,
                Path.GetFileNameWithoutExtension(context.SourcePath) + "_" + Guid.NewGuid().ToString("N") + AssetFile.Extension);

            string workingDir = Path.GetDirectoryName(exe) ?? ".";
            return new ExternalImportCommand(
                exe,
                new[] { context.SourcePath, output },
                workingDir,
                output,
                TimeSpan.FromMinutes(5));
        }
    }
}
