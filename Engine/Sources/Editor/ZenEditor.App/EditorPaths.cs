using System;
using System.IO;
using System.Collections.Generic;
using ZenEditor.Core;

namespace ZenEditor.App
{
    /// <summary>
    /// コンテンツルート（engine 配下の固定パス）を解決する。
    /// 解決順: 環境変数 ZEN_ENGINE_DIR → 実行ファイルから上位を辿って Engine ルートを探索 → 既定値。
    /// </summary>
    internal static class EditorPaths
    {
        private const string FallbackEngineDir = "E:/Zen/Engine";

        public static string ResolveEngineDir()
        {
            string? fromEnv = Environment.GetEnvironmentVariable("ZEN_ENGINE_DIR");
            if (!string.IsNullOrEmpty(fromEnv) && Directory.Exists(fromEnv))
            {
                return PathHelper.Normalize(fromEnv);
            }

            // bin/<cfg>/<tfm> から上位を辿り、"Assets" と "Sources" を持つフォルダ(=Engine ルート)を探す。
            DirectoryInfo? dir = new DirectoryInfo(AppContext.BaseDirectory);
            while (dir != null)
            {
                if (Directory.Exists(Path.Combine(dir.FullName, "Assets")) &&
                    Directory.Exists(Path.Combine(dir.FullName, "Sources")))
                {
                    return PathHelper.Normalize(dir.FullName);
                }
                dir = dir.Parent;
            }

            return FallbackEngineDir;
        }

        /// <summary>
        /// ビューポートに埋め込むランタイム exe を解決する。
        /// 解決順: 環境変数 ZEN_RUNTIME_EXE → engine/binaries/win64/Zen-Entry.exe。
        /// </summary>
        public static string ResolveEngineExe()
        {
            string? fromEnv = Environment.GetEnvironmentVariable("ZEN_RUNTIME_EXE");
            if (!string.IsNullOrEmpty(fromEnv))
            {
                return PathHelper.Normalize(fromEnv);
            }

            string engineDir = ResolveEngineDir();
            return PathHelper.Normalize(Path.Combine(engineDir, "binaries", "win64", "Zen-Entry.exe"));
        }

        /// <summary>コンテンツルート登録（仮想ルート "/Assets" を engine の Assets フォルダにマップ）。</summary>
        public static void ConfigureContentRoots()
        {
            string engineDir = ResolveEngineDir();
            string assetsDir = PathHelper.Combine(engineDir, "Assets");

            LongPackagePathsSingleton.Configure(new List<PathPair>
            {
                new PathPair { RootPath = "/Assets", ContentPath = assetsDir },
            });
        }
    }
}
