using System;
using System.Collections.Concurrent;
using System.IO;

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

        /// <summary>
        /// エンジンのルート(<c>Engine/</c> = binaries/tools の 2 つ上。見つからなければ null)。プラグインの解決結果
        /// (Intermediate/Plugins/ResolvedPlugins.json)とプラグインのフォルダ(Plugins/)はここから引く。
        /// </summary>
        public static string? EngineRootDir => ToolsDir is { } tools ? Directory.GetParent(tools)?.Parent?.FullName : null;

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
        /// ツールバイナリの内容ハッシュ(xxHash128 = <see cref="AssetHash"/>)。cook キャッシュキー用:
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
            return _stampCache.GetOrAdd((path, writeTicks), static key => AssetHash.OfFileHex(key.Path));
        }

        // ソーススタンプ。(マニフェストパス, マニフェスト mtime, ツール mtime) をキーに 1 回だけ計算する
        // (ソース編集 → ツール再ビルドでツール mtime が変わり、次の解決で再計算される)。
        private static readonly ConcurrentDictionary<(string Manifest, long ManifestTicks, long ToolTicks), string>
            _sourceStampCache = new();

        /// <summary>
        /// ツールの**ソース閉包ハッシュ**(cook キャッシュキー用)。Sharpmake 生成の
        /// <c>&lt;ツール名&gt;.stamp.json</c>(リンク閉包の全ソース一覧)を読み、その**内容**を xxHash128 で畳む。
        /// <see cref="ToolStamp"/>(バイナリ内容ハッシュ)との違い:
        /// MSVC バイナリは非決定的(TimeDateStamp/PDB GUID)なので、Rebuild しただけ・マシンが違うだけで
        /// stamp が割れる。ソース閉包ハッシュは「同一ソース → 同一 stamp」がマシン横断で成立し、
        /// 共有 cook キャッシュの土台になる。閉包はバイナリをリンクしている依存グラフから機械生成される
        /// ため、手書き宣言の「漏れ=偽陰性」は起きない(<see cref="ToolManifest"/> と同原理)。
        ///
        /// バイナリより新しいソースがある場合(編集後・再ビルド前の cook)は <see cref="ToolStamp"/> へ
        /// フォールバックする — ディスク上のバイナリの挙動は旧ソース由来なので、現行ソースのハッシュを
        /// キーにすると「再ビルド後も stamp が変わらず旧ツールの産物を掴む」偽陰性になる。
        /// マニフェスト未生成(プロジェクト再生成前)も同様にフォールバック。
        /// </summary>
        public static string ToolSourceStamp(string fileName)
        {
            string? toolPath = ResolveTool(fileName);
            if (toolPath == null)
            {
                return "missing"; // cook 自体が失敗するのでキーの質は不問(ToolStamp と同じ規約)
            }
            string? manifestPath = ResolveTool(fileName + ".stamp.json");
            if (manifestPath == null)
            {
                return ToolStamp(fileName);
            }
            long manifestTicks = File.GetLastWriteTimeUtc(manifestPath).Ticks;
            long toolTicks = File.GetLastWriteTimeUtc(toolPath).Ticks;
            // マニフェスト内パスはエンジンルート相対(sharpmake の正規化どおり)。
            // ToolsDir = <エンジンルート>/Binaries/tools からルートを導出する。
            string engineRoot = Path.GetFullPath(Path.Combine(ToolsDir!, "..", ".."));
            return _sourceStampCache.GetOrAdd((manifestPath, manifestTicks, toolTicks),
                key => ComputeToolSourceStamp(key.Manifest, engineRoot, key.ToolTicks)
                    ?? ToolStamp(fileName));
        }

        // マニフェストを読んで閉包のソース内容ハッシュを計算する。null = 不整合
        // (マニフェスト破損/ファイル欠落/バイナリより新しいソース)— 呼び出し側が ToolStamp へ落とす。
        internal static string? ComputeToolSourceStamp(string manifestPath, string engineRoot, long toolWriteTicks)
        {
            string targetText;
            string[] files;
            try
            {
                using var document = System.Text.Json.JsonDocument.Parse(File.ReadAllBytes(manifestPath));
                targetText = document.RootElement.GetProperty("target").GetString() ?? string.Empty;
                var fileList = new System.Collections.Generic.List<string>();
                foreach (System.Text.Json.JsonElement element in document.RootElement.GetProperty("files").EnumerateArray())
                {
                    string? value = element.GetString();
                    if (!string.IsNullOrEmpty(value))
                    {
                        fileList.Add(value);
                    }
                }
                files = fileList.ToArray();
            }
            catch (Exception)
            {
                return null; // 壊れたマニフェスト = fail-safe(過剰再 cook 側)
            }
            Array.Sort(files, StringComparer.Ordinal); // 生成側もソート済みだが、キーの安定性はここで保証する

            var hash = AssetHash.CreateIncremental();
            hash.Append(System.Text.Encoding.UTF8.GetBytes("target:" + targetText));
            foreach (string relativePath in files)
            {
                string fullPath = Path.Combine(engineRoot, relativePath);
                if (!File.Exists(fullPath))
                {
                    // 閉包のファイルが消えている = マニフェストが古い(プロジェクト未再生成)。
                    return null;
                }
                if (File.GetLastWriteTimeUtc(fullPath).Ticks > toolWriteTicks)
                {
                    // ソースがバイナリより新しい = 編集後・再ビルド前。バイナリの挙動は旧ソース由来なので
                    // ソーススタンプは嘘になる(上記 doc コメント参照)。
                    return null;
                }
                hash.Append(System.Text.Encoding.UTF8.GetBytes("src:" + relativePath + "="));
                hash.Append(File.ReadAllBytes(fullPath));
            }
            return "ss:" + hash.ToHex();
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
