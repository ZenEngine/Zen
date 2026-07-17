using System;
using System.Collections.Concurrent;
using System.IO;
using System.Security.Cryptography;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// C++ エンジンの host tool(<c>binaries/tools</c>)を解決する dev 向けロケータ。
    /// 依存 <c>Zen-*.dll</c> もこのディレクトリに同居する。解決順:
    /// 環境変数 <c>ZEN_ENGINE_TOOLS_DIR</c> → <see cref="EditorPaths.EngineDir"/> / プロセス基準から上方向探索。
    /// </summary>
    /// <remarks>
    /// public なのは、**モジュールが自分の cooker を所有できる**ようにするため
    /// (ネイティブ cook host へ P/Invoke する cooker は、この解決器とツールスタンプが要る)。
    /// </remarks>
    public static class EngineTools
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

        // ツールバイナリのスタンプ。(パス, 更新時刻) をキーに 1 回だけハッシュする
        // (セッション中にツールを再ビルドしても次の解決で検知される)。
        private static readonly ConcurrentDictionary<(string Path, long WriteTicks), string> _stampCache = new();

        /// <summary>
        /// ツールバイナリの内容ハッシュ(SHA-256 の先頭 16 hex)。cook キャッシュキー用:
        /// **cooker 実装(ネイティブツール)が変わると自動で全対象が再 cook される**(手動バージョン管理の
        /// 上げ忘れを構造的に排除)。ツール未解決は "missing"(cook 自体が失敗するのでキーの質は不問)。
        /// </summary>
        public static string ToolStamp(string fileName)
        {
            string? path = ResolveTool(fileName);
            if (path == null)
            {
                return "missing";
            }
            long writeTicks = File.GetLastWriteTimeUtc(path).Ticks;
            return _stampCache.GetOrAdd((path, writeTicks), static key =>
            {
                using var stream = new FileStream(key.Path, FileMode.Open, FileAccess.Read, FileShare.Read);
                return Convert.ToHexString(SHA256.HashData(stream))[..16];
            });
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
