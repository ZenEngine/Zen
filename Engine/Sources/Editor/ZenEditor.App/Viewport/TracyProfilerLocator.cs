using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ZenEditor.App.Config;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// Tracy プロファイラ **GUI**(<c>tracy-profiler.exe</c>)の実体を解決する。
    ///
    /// <para>
    /// GUI は同梱していない(クライアントとプロトコル版が一致していないと接続できず、版の管理を勝手に
    /// やると「繋がらない」の原因になるため。<see cref="RuntimeLocator"/> と同じ「明示指定 → 既定の探索」方針)。
    /// 探索順:
    /// <list type="number">
    ///   <item><see cref="RuntimeSettings.TracyProfilerExe"/>(明示指定。存在しなければ失敗として理由を返す)</item>
    ///   <item><c>Engine/binaries/tools/tracy-profiler.exe</c>(他のツールと同じ置き場所)</item>
    ///   <item><c>Engine/Thirdparty/tracy/profiler/**/tracy-profiler.exe</c>(自前で cmake ビルドした出力)</item>
    /// </list>
    /// </para>
    /// </summary>
    internal static class TracyProfilerLocator
    {
        private const string ExeName = "tracy-profiler.exe";

        /// <summary>
        /// 同梱している Tracy **クライアント**の版。GUI はこの版でないと接続できない。
        ///
        /// <para>
        /// 定数で持つ(<c>TracyVersion.hpp</c> を実行時に読まない): エディタ配布物に Thirdparty の
        /// ソースが入っている保証がなく、読めた環境でだけ版を言う挙動になってしまうため。
        /// Thirdparty を更新したときの取りこぼしは、ヘッダと突き合わせるテスト
        /// (<c>TracyProfilerLocatorTests</c>。常にリポジトリ内で走る)が落ちて気付く。
        /// </para>
        ///
        /// <para>
        /// なお **GUI 側の版は exe から読めない**: Tracy の win32 リソース(<c>profiler/win32/Tracy.rc</c>)は
        /// アイコンだけで <c>VS_VERSION_INFO</c> を持たないため、ファイルバージョン情報が入らない。
        /// 不一致の検出は Tracy 自身の接続時プロトコルチェックに任せ、ここでは「必要な版」を伝えるに留める。
        /// </para>
        /// </summary>
        public const string ClientVersion = "0.13.1";

        /// <summary>解決結果。<see cref="ExePath"/> が空なら失敗で、<see cref="Reason"/> に理由(UI へ出す文)が入る。</summary>
        public readonly record struct Result(string ExePath, string Reason)
        {
            public bool Found => !string.IsNullOrEmpty(ExePath);
        }

        public static Result Resolve(RuntimeSettings settings)
        {
            // 1) 明示指定。存在しないなら**探索へ落とさない**(誤設定を黙って無かったことにしない)。
            string configured = settings.TracyProfilerExe;
            if (!string.IsNullOrWhiteSpace(configured))
            {
                string full = Path.GetFullPath(configured.Trim());
                return File.Exists(full)
                    ? new Result(full, string.Empty)
                    : new Result(string.Empty, $"設定(Runtime ▸ Profiling ▸ Tracy profiler exe)の exe が見つかりません: {full}");
            }

            foreach (string engineDir in EnumerateEngineDirs())
            {
                // 2) 他のツールと同じ置き場所。
                string tools = Path.Combine(engineDir, "binaries", "tools", ExeName);
                if (File.Exists(tools))
                {
                    return new Result(tools, string.Empty);
                }

                // 3) 自前ビルド(cmake の出力先は構成によって違うので profiler 配下を再帰で探す)。
                string profilerDir = Path.Combine(engineDir, "Thirdparty", "tracy", "profiler");
                if (Directory.Exists(profilerDir) && FindUnder(profilerDir) is { } built)
                {
                    return new Result(built, string.Empty);
                }
            }

            return new Result(string.Empty,
                $"Tracy プロファイラ GUI(tracy-profiler.exe v{ClientVersion})が見つかりません。"
                + "クライアントと同じ版の exe を用意して、設定で指定してください。");
        }

        /// <summary>profiler ディレクトリ配下から exe を 1 つ探す(新しいものを優先)。列挙エラーは無視する。</summary>
        private static string? FindUnder(string root)
        {
            try
            {
                return Directory.EnumerateFiles(root, ExeName, SearchOption.AllDirectories)
                    .OrderByDescending(File.GetLastWriteTimeUtc)
                    .FirstOrDefault();
            }
            catch (Exception)
            {
                return null; // アクセス拒否・途中で消えた等は「無かった」と同じ扱い
            }
        }

        /// <summary>
        /// 実エンジンルート候補(<c>binaries/win64</c> を含む祖先)。エディタ exe は
        /// <c>Engine/Sources/Editor/.../bin/...</c> 配下なので上方向に辿る(RuntimeLocator と同じ手)。
        /// </summary>
        private static IEnumerable<string> EnumerateEngineDirs()
        {
            for (DirectoryInfo? dir = new DirectoryInfo(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
            {
                if (Directory.Exists(Path.Combine(dir.FullName, "binaries", "win64")))
                {
                    yield return dir.FullName;
                }
            }
        }
    }
}
