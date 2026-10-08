using Xunit;
using ZenEditor.App;
using ZenEditor.Core;

namespace ZenEditor.Tests
{
    /// <summary>About のバージョン情報: エディタ版が取れ、Copy 用テキストにプロジェクト名と実行環境が載る。</summary>
    public sealed class EditorVersionInfoTests
    {
        [Fact]
        public void EditorVersion_IsNonEmpty()
        {
            Assert.False(string.IsNullOrWhiteSpace(EditorVersionInfo.EditorVersion));
            Assert.False(string.IsNullOrWhiteSpace(EditorVersionInfo.DotNetVersion));
            Assert.False(string.IsNullOrWhiteSpace(EditorVersionInfo.AvaloniaVersion));
        }

        [Fact]
        public void FormatReport_ContainsProjectAndEnvironment()
        {
            var project = new ZenProject { Name = "Sandbox", FilePath = "E:/x/Sandbox.znproj", EngineVersion = "0.1.0", FileVersion = 1 };
            string report = EditorVersionInfo.FormatReport(project);

            Assert.Contains("Project: Sandbox", report);
            Assert.Contains("Project file: E:/x/Sandbox.znproj", report);
            Assert.Contains("EngineVersion: 0.1.0", report);
            Assert.Contains("Avalonia: ", report);
            Assert.Contains("Commit: ", report); // git が無い環境でも "-" で行は出る
        }

        [Fact]
        public void EditorVersion_ComesFromEngineJson()
        {
            // エディタの版の真実 = エンジンのルートの Engine.json(csproj がビルド時に埋め込む)。既定の 1.0.0 のままにならない。
            string? engineJson = null;
            for (var dir = new System.IO.DirectoryInfo(System.AppContext.BaseDirectory); dir != null; dir = dir.Parent)
            {
                string candidate = System.IO.Path.Combine(dir.FullName, "Engine.json");
                if (System.IO.File.Exists(candidate))
                {
                    engineJson = candidate;
                    break;
                }
            }
            Assert.NotNull(engineJson);
            using var doc = System.Text.Json.JsonDocument.Parse(System.IO.File.ReadAllText(engineJson!));
            Assert.Equal(doc.RootElement.GetProperty("version").GetString(), EditorVersionInfo.EditorVersion);
        }

        [Fact]
        public void ShortLabel_ShowsVersionAndShortCommit()
        {
            Assert.Equal("V 0.1.0 (281d3a0)", EditorVersionInfo.FormatShortLabel("0.1.0", "281d3a0bc4fbd8654975b1437a2440a22fe59ddc"));
            Assert.Equal("V 0.1.0 (abc)", EditorVersionInfo.FormatShortLabel("0.1.0", "abc"));
            Assert.Equal("V 0.1.0", EditorVersionInfo.FormatShortLabel("0.1.0", "-")); // git が無い環境
        }
    }
}
