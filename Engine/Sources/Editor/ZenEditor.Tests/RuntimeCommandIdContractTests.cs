using System;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using Xunit;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ランタイム(C++ EditorRuntime)がキー入力をエディタのコマンドへ転送するときの**コマンド id(文字列)**が、エディタ側で
    /// 登録されていること。C# のコマンドを改名して C++ の文字列を直し忘れると、ビューポートの Delete / G 等が黙って効かなくなる
    /// (2026-09-30 に Scene.DeleteSelection → Scene.Delete の改名で実際に起きた)。
    /// </summary>
    public class RuntimeCommandIdContractTests
    {
        private static readonly Regex SentCommand = new(@"commandId\s*=\s*u8""([A-Za-z]+\.[A-Za-z0-9.]+)""");

        private static string SourcesRoot()
        {
            for (DirectoryInfo? dir = new(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
            {
                string candidate = Path.Combine(dir.FullName, "Engine", "Sources");
                if (File.Exists(Path.Combine(candidate, "EditorRuntime", "Private", "EditorPickingSubsystem.cpp")))
                {
                    return candidate;
                }
            }
            throw new DirectoryNotFoundException("Engine/Sources が見つかりません。");
        }

        [Fact]
        public void CommandsForwardedByTheRuntime_AreRegisteredInTheEditor()
        {
            string root = SourcesRoot();
            string cpp = File.ReadAllText(Path.Combine(root, "EditorRuntime", "Private", "EditorPickingSubsystem.cpp"));
            string[] sent = SentCommand.Matches(cpp).Select(m => m.Groups[1].Value).Distinct().ToArray();
            Assert.NotEmpty(sent); // 抜き出しが空振りしていないこと(書き方が変わったらこのテストも直す)

            string editor = string.Join("\n", Directory.EnumerateFiles(Path.Combine(root, "Editor"), "*.cs", SearchOption.AllDirectories)
                .Where(path => !path.Contains($"{Path.DirectorySeparatorChar}obj{Path.DirectorySeparatorChar}")
                    && !path.Contains($"{Path.DirectorySeparatorChar}bin{Path.DirectorySeparatorChar}")
                    && !path.Contains($"{Path.DirectorySeparatorChar}ZenEditor.Tests{Path.DirectorySeparatorChar}"))
                .Select(File.ReadAllText));
            foreach (string id in sent)
            {
                Assert.True(Regex.IsMatch(editor, $@"Id\s*=\s*""{Regex.Escape(id)}"""),
                    $"ランタイムが送るコマンド {id} がエディタに登録されていない(CommandDescriptor.Id)");
            }
        }
    }
}
