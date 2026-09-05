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

        public object? CreateDefaultOptions() => new FbxImportOptions();

        public ExternalImportCommand BuildCommand(AssetImportContext context)
        {
            // 見つからなければ名前のみ渡す(ドライバが存在チェックで失敗報告する)。
            string exe = EngineTools.ResolveTool(ToolExe) ?? ToolExe;

            // 設定 → ツール引数。native が解釈する項目だけ渡す(マテリアル/テクスチャ/サブフォルダは C# 側の合成で扱う)。
            var options = context.Options as FbxImportOptions;
            var args = new System.Collections.Generic.List<string>(4) { context.SourcePath };

            // 出力は temp の一意ディレクトリ。ツールは **メッシュノードごとに <ノード名>.znasset を生成**し
            // (Unity/UE の Combine off と同じ)、ドライバがディレクトリ内の生成物をすべて対象フォルダへ採用する。
            string outputDir = Path.Combine(
                Path.GetTempPath(), "ZenFbxImport",
                Path.GetFileNameWithoutExtension(context.SourcePath) + "_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(outputDir);
            args.Add(outputDir);
            if (options is { MetersPerUnit: > 0.0 })
            {
                args.Add("--unit-scale=" + options.MetersPerUnit.ToString("R", System.Globalization.CultureInfo.InvariantCulture));
            }

            string workingDir = Path.GetDirectoryName(exe) ?? ".";
            return new ExternalImportCommand(
                exe,
                args,
                workingDir,
                outputDir,
                TimeSpan.FromMinutes(5));
        }
    }
}
