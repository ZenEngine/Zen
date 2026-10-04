using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// AI クライアントに書く MCP サーバーの設定(Docs/Design/Operations.md §5)。MCP サーバーは <c>zen --project &lt;.znproj&gt; mcp</c>(stdio)で、
    /// エディタの接続先は発見ファイルから引く = 設定にポートを書かない(エディタの再起動で設定が古くならない)。
    /// <c>zen mcp config</c> とエディタのメニュー(Help)が同じ文面を出す。
    /// </summary>
    public static class McpClientConfig
    {
        /// <summary>zen の場所を上書きする環境変数(配布レイアウトが dev と違うとき)。</summary>
        public const string ZenExeVariable = "ZEN_CLI_EXE";

        private static readonly JsonSerializerOptions Indented = new()
        {
            WriteIndented = true,
            Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping, // パスの日本語を \u にしない(人が読んで貼る)
        };

        /// <summary>サーバーの引数(<paramref name="prefix"/> = <c>dotnet zen.dll</c> で動かすときの dll など)。</summary>
        public static IReadOnlyList<string> Arguments(IEnumerable<string> prefix, string? projectFile)
        {
            var args = new List<string>(prefix);
            if (!string.IsNullOrEmpty(projectFile))
            {
                args.Add("--project");
                args.Add(projectFile);
            }
            args.Add("mcp");
            return args;
        }

        /// <summary><c>{"mcpServers": {"&lt;name&gt;": {"command": …, "args": […]}}}</c>(多くのクライアントが読む形)。</summary>
        public static string Build(string name, string command, IReadOnlyList<string> args)
        {
            var array = new JsonArray();
            foreach (string a in args)
            {
                array.Add(a);
            }
            var root = new JsonObject
            {
                ["mcpServers"] = new JsonObject
                {
                    [name] = new JsonObject { ["command"] = command, ["args"] = array },
                },
            };
            return root.ToJsonString(Indented);
        }

        /// <summary>
        /// エディタから見た zen の実行ファイル: 環境変数 → エディタと同じフォルダ → dev レイアウト
        /// (<c>&lt;Editor&gt;/ZenEditor.App/bin/&lt;Config&gt;/&lt;tfm&gt;/</c> ↔ <c>&lt;Editor&gt;/ZenEditor.CLI/bin/&lt;Config&gt;/&lt;tfm&gt;/zen.exe</c>)。
        /// 見つからなければ null(呼び手は黙って進まず、何が無いかを出す)。
        /// </summary>
        public static string? ResolveZenExeFromEditor(string editorBaseDirectory)
        {
            string? env = Environment.GetEnvironmentVariable(ZenExeVariable);
            if (!string.IsNullOrEmpty(env))
            {
                return File.Exists(env) ? Path.GetFullPath(env) : null;
            }
            string baseDir = editorBaseDirectory.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            string exeName = OperatingSystem.IsWindows() ? "zen.exe" : "zen";
            string beside = Path.Combine(baseDir, exeName);
            if (File.Exists(beside))
            {
                return beside;
            }
            string tfm = Path.GetFileName(baseDir);
            string config = Path.GetFileName(Path.GetDirectoryName(baseDir) ?? string.Empty);
            string? project = Path.GetDirectoryName(Path.GetDirectoryName(Path.GetDirectoryName(baseDir))); // …/ZenEditor.App
            string? editorRoot = project == null ? null : Path.GetDirectoryName(project);                   // …/Editor
            if (editorRoot == null)
            {
                return null;
            }
            string dev = Path.Combine(editorRoot, "ZenEditor.CLI", "bin", config, tfm, exeName);
            return File.Exists(dev) ? dev : null;
        }
    }
}
