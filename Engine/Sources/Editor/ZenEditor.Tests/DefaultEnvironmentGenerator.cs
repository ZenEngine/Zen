using System;
using System.Diagnostics;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// エンジン同梱の既定プレビュー環境(Engine/Content/Preview/DefaultEnvironment.znasset)の
    /// **再生成ツール**(通常のテスト実行では no-op)。実行方法:
    ///   ZEN_GENERATE_DEFAULT_ENV=1 dotnet test --filter DefaultEnvironmentGenerator
    /// Default.hdr → TextureCubeAsset(source .znasset。**GUID は固定** = 再生成しても参照が壊れない)
    /// → Zen-TextureCooker --cube → cooked .znasset。ランタイム(PreviewSessionSubsystem)は
    /// cooked を RegisterAssetFile で登録して環境ソースにする(ファイル直読みの例外経路は廃止済み)。
    /// TextureCubeProduct のレイアウト変更(version bump)時はこれで焼き直すこと。
    /// </summary>
    public sealed class DefaultEnvironmentGenerator
    {
        // 固定 GUID(エンジン既定環境の安定 identity)。変更しないこと。
        private static readonly AssetId DefaultEnvironmentId = new(0x5A454E5F454E5631ul, 0x44454641554C5445ul);

        [Fact]
        public void GenerateDefaultEnvironmentAssets()
        {
            if (Environment.GetEnvironmentVariable("ZEN_GENERATE_DEFAULT_ENV") != "1")
            {
                return; // 通常実行では何もしない(再生成ツール)
            }

            string? toolsDir = EngineTools.ToolsDir;
            Assert.NotNull(toolsDir);
            string engineDir = Path.GetFullPath(Path.Combine(toolsDir!, "..", ".."));
            string previewDir = Path.Combine(engineDir, "Content", "Preview");
            string hdrPath = Path.Combine(previewDir, "Default.hdr");
            Assert.True(File.Exists(hdrPath), $"missing {hdrPath}");

            // ---- source .znasset(bulk[0] = 元 .hdr バイト列。GUID 固定)。 ----
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TextureCubeAsset), DisplayName = "Texture Cube" });
            var serializer = new AssetSerializer(types);

            var importer = new TextureCubeImporter();
            AssetImportResult imported = importer.Import(new AssetImportContext { SourcePath = hdrPath });
            Assert.True(imported.Success, string.Join("; ", imported.Errors));
            var cube = (TextureCubeAsset)imported.Assets[0];
            cube.Name = "DefaultEnvironment";

            string sourcePath = Path.Combine(previewDir, "DefaultEnvironment.znasset");
            File.WriteAllBytes(sourcePath, serializer.Write(cube, DefaultEnvironmentId, editorMetadata: null));

            // ---- cook(実ツール)→ cooked .znasset。 ----
            string? tool = EngineTools.ResolveTool("Zen-TextureCooker.exe");
            Assert.NotNull(tool);
            string cookedPath = Path.Combine(previewDir, "DefaultEnvironment.cooked.znasset");
            var psi = new ProcessStartInfo(tool!) { UseShellExecute = false };
            psi.ArgumentList.Add("--in");
            psi.ArgumentList.Add(sourcePath);
            psi.ArgumentList.Add("--out");
            psi.ArgumentList.Add(cookedPath);
            psi.ArgumentList.Add("--cube");
            using Process process = Process.Start(psi)!;
            Assert.True(process.WaitForExit(120_000), "texcook timed out");
            Assert.Equal(0, process.ExitCode);

            Assert.True(AssetFile.TryReadHeader(cookedPath, out AssetFileHeader header));
            Assert.Equal(DefaultEnvironmentId, header.AssetId);
            Assert.Equal(AssetTypeId.Hash("Zen.TextureCube"), header.AssetTypeId); // 'TEXC'
        }
    }
}
