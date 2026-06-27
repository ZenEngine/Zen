using System;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// C++ エンジンの host tool(<c>binaries/tools</c>)を解決する dev 向けロケータ。
    /// 依存 <c>Zen-*.dll</c> もこのディレクトリに同居する。解決順:
    /// 環境変数 <c>ZEN_ENGINE_TOOLS_DIR</c> → <see cref="EditorPaths.EngineDir"/> / プロセス基準から上方向探索。
    /// </summary>
    internal static class EngineTools
    {
        /// <summary>binaries/tools の絶対パス(見つからなければ null)。</summary>
        public static string? ToolsDir { get; } = Resolve();

        /// <summary>tools 配下のファイルの絶対パス(存在すれば返す。無ければ null)。</summary>
        public static string? ResolveTool(string fileName)
        {
            if (ToolsDir == null)
            {
                return null;
            }
            string path = Path.Combine(ToolsDir, fileName);
            return File.Exists(path) ? path : null;
        }

        private static string? Resolve()
        {
            string? env = Environment.GetEnvironmentVariable("ZEN_ENGINE_TOOLS_DIR");
            if (!string.IsNullOrEmpty(env) && Directory.Exists(env))
            {
                return Path.GetFullPath(env);
            }
            foreach (string start in new[] { EditorPaths.EngineDir, AppContext.BaseDirectory })
            {
                if (string.IsNullOrEmpty(start))
                {
                    continue;
                }
                for (DirectoryInfo? dir = new DirectoryInfo(start); dir != null; dir = dir.Parent)
                {
                    string candidate = Path.Combine(dir.FullName, "binaries", "tools");
                    if (Directory.Exists(candidate))
                    {
                        return candidate;
                    }
                }
            }
            return null;
        }
    }
}
