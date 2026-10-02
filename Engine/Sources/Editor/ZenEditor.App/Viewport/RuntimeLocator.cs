using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.App.Config;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// 埋め込みランタイム(<c>Zen-Entry.exe</c>)の実体を解決する。
    /// <see cref="RuntimeSettings"/> にエディタの構成(Debug/Release)ごとの明示パスがあればそれを使う。
    /// 空(既定)なら、エディタと同じ構成の dev レイアウト
    /// (<c>binaries/win64/&lt;config&gt;/Zen-Entry.exe</c> を上方向探索)を使う。
    /// どちらも見つからなければ <see cref="FileNotFoundException"/>(呼び出し側=composition root が握ってログにエラーを出す)。
    /// </summary>
    internal static class RuntimeLocator
    {
        private const string RuntimeExeName = "Zen-Entry.exe";

        public static string ResolveRuntimeExe(RuntimeSettings settings)
        {
            // 明示パスはエディタ自身のビルド構成ごと。既定のフォルダは Native configuration(既定 Profile。
            // cook 用ツールと同じ構成 = EngineTools.NativeConfigurationFolder。Settings の Runtime / ZEN_NATIVE_CONFIG)。
#if DEBUG
            string configuredPath = settings.DebugRuntimeExe;
#else
            string configuredPath = settings.ReleaseRuntimeExe;
#endif
            string defaultConfig = ZenEditor.Core.Assets.EngineTools.NativeConfigurationFolder;

            // 明示指定があればそれを最優先(存在しなければ例外=誤設定を黙って握りつぶさない)。
            if (!string.IsNullOrWhiteSpace(configuredPath))
            {
                string full = Path.GetFullPath(configuredPath.Trim());
                if (File.Exists(full))
                {
                    return full;
                }
                throw new FileNotFoundException(
                    "Settings(Runtime)で指定されたランタイム exe が見つかりません: " + full);
            }

            // 既定: dev レイアウトの同構成フォルダ。各 config フォルダは自己完結なのでその場から起動できる。
            var searched = new List<string>();
            foreach (string binDir in EnumerateBinDirs())
            {
                string exe = Path.Combine(binDir, defaultConfig, RuntimeExeName);
                searched.Add(exe);
                if (File.Exists(exe))
                {
                    return exe;
                }
            }

            throw new FileNotFoundException(
                $"ランタイム(Zen-Entry.exe)が見つかりません。{defaultConfig} 構成をビルドするか、"
                + "Settings の Runtime で exe パスを指定してください。探索したパス: " + string.Join(" ; ", searched));
        }

        // エンジンルートを上方向探索し、存在する binaries/win64 ディレクトリを列挙する
        // (dev レイアウト: エディタ exe は Engine/Sources/Editor/.../bin/... 配下 → 上に辿ると Engine/binaries)。
        private static IEnumerable<string> EnumerateBinDirs()
        {
            for (DirectoryInfo? dir = new DirectoryInfo(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
            {
                string candidate = Path.Combine(dir.FullName, "binaries", "win64");
                if (Directory.Exists(candidate))
                {
                    yield return candidate;
                }
            }
        }
    }
}
