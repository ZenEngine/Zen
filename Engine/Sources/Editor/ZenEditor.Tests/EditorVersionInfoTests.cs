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
    }
}
