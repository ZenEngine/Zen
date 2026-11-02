using System;
using System.Collections.Concurrent;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>ネイティブのバイナリ(ランタイム / cook 用ツール)の構成。</summary>
    public enum NativeConfiguration
    {
        /// <summary>最適化あり + アサート + 計測(既定)。</summary>
        Profile,
        /// <summary>最適化なし(デバッガで追う用)。</summary>
        Debug,
    }

    /// <summary>
    /// C++ エンジンの host tool(<c>binaries/tools</c>)を解決する dev 向けロケータ。
    /// 依存 <c>Zen-*.dll</c> もこのディレクトリに同居する。解決 = <see cref="EditorPaths.EngineDir"/> → プロセス基準の順に
    /// 上方向へ <c>binaries/tools</c> を探す(場所を外から上書きする手段は無い。見つからなければ null = 呼び出し側が失敗させる)。
    /// </summary>
    /// <remarks>
    /// public なのは、**モジュールが自分の cooker を所有できる**ようにするため
    /// (ネイティブ cook host へ P/Invoke する cooker は、この解決器とツールスタンプが要る)。
    /// </remarks>
    public static class EngineTools
    {
        /// <summary>binaries/tools の絶対パス(見つからなければ null)。Debug 構成のホストツールの置き場で、構成別の置き場の基準。</summary>
        public static string? ToolsDir { get; } = Resolve();

        // ===== ネイティブの構成(EditorPerfMeasurement.md §9)=====
        // ランタイム(ビューポートの Zen-Entry)と cook 用ツールは別々に選ぶ。ランタイムを Debug にしてゲーム / エンジンを
        // デバッガで追っても、cook は既定の Profile のツールのまま(cook の結果とキャッシュが構成で割れない。UE の DebugGame Editor で
        // エンジン側の cook 処理が最適化ありのままなのと同じ考え)。cook 用ツールを Debug にするのは cooker 自体を追うときだけ。

        /// <summary>zen.exe の全体オプション: cook 用ツールの構成(<c>debug</c> / <c>profile</c>)。エディタは子の zen.exe へこれで自分の構成を渡す。</summary>
        public const string CookToolsConfigurationOption = "--cook-tools-config";

        /// <summary>
        /// zen.exe の全体オプション: メッシュレット cook の変種(実験用。'+' 区切りの印。解釈は C++ の <c>ApplyMeshletBuildVariant</c> =
        /// MeshletCookQuality.md §51.12)。省略 = 既定の cook。StaticMesh の cooker がネイティブへ渡し、cook のキー(CacheStamp)にも足す。
        /// 運用中の Cooked と混ぜないため、通常は <see cref="EditorPaths.CookCacheDirOption"/> と一緒に使う。
        /// </summary>
        public const string MeshletVariantOption = "--meshlet-variant";

        private static string? _meshletCookVariant;

        /// <summary>メッシュレット cook の変種(null = 既定)。</summary>
        public static string? MeshletCookVariant => _meshletCookVariant;

        public static void SetMeshletCookVariant(string? variant) =>
            _meshletCookVariant = string.IsNullOrWhiteSpace(variant) ? null : variant.Trim();

        private static NativeConfiguration? _configuredNativeConfiguration;
        private static NativeConfiguration? _configuredCookToolsConfiguration;

        /// <summary>
        /// ランタイム(Zen-Entry)の構成。エディタの設定(<see cref="SetConfiguredNativeConfiguration"/>)→ 既定 Profile。
        /// </summary>
        public static NativeConfiguration NativeConfiguration => _configuredNativeConfiguration ?? NativeConfiguration.Profile;

        /// <summary>
        /// cook 用ホストツールの構成。起動時に入れた値(エディタ = 設定、zen.exe = <see cref="CookToolsConfigurationOption"/>)→ 既定 Profile。
        /// ランタイムの構成とは独立(ランタイムを Debug にしても cook は Profile のツール)。
        /// </summary>
        public static NativeConfiguration CookToolsConfiguration => _configuredCookToolsConfiguration ?? NativeConfiguration.Profile;

        /// <summary>エディタの設定で選んだランタイムの構成を入れる(起動時)。</summary>
        public static void SetConfiguredNativeConfiguration(NativeConfiguration configuration) =>
            _configuredNativeConfiguration = configuration;

        /// <summary>
        /// cook 用ツールの構成を入れる(エディタ = 設定の値、zen.exe = <see cref="CookToolsConfigurationOption"/> の値)。
        /// cooker がツールを解決する前(起動時)に呼ぶ
        /// (解決済みのツールのパスは型の初期化時に固定されるので、途中で変えても反映されない = 設定は要再起動)。
        /// </summary>
        public static void SetConfiguredCookToolsConfiguration(NativeConfiguration configuration) =>
            _configuredCookToolsConfiguration = configuration;

        /// <summary>構成のフォルダ名(<c>debug</c> / <c>profile</c>。ランタイムの <c>binaries/win64/&lt;名前&gt;</c> と同じ)。</summary>
        public static string FolderOf(NativeConfiguration configuration) =>
            configuration == NativeConfiguration.Debug ? "debug" : "profile";

        /// <summary>
        /// 構成の名前(<c>debug</c> / <c>profile</c>。大文字小文字は問わない)を読む。それ以外は false
        /// (呼び出し側は黙って既定に戻さず失敗させる)。<see cref="FolderOf"/> の逆。
        /// </summary>
        public static bool TryParseConfiguration(string? text, out NativeConfiguration configuration)
        {
            switch (text?.Trim().ToLowerInvariant())
            {
                case "debug":
                    configuration = NativeConfiguration.Debug;
                    return true;
                case "profile":
                    configuration = NativeConfiguration.Profile;
                    return true;
                default:
                    configuration = NativeConfiguration.Profile;
                    return false;
            }
        }

        /// <summary>ランタイムの構成のフォルダ名。</summary>
        public static string NativeConfigurationFolder => FolderOf(NativeConfiguration);

        /// <summary>
        /// cook 用ホストツールの置き場: Debug = <c>binaries/tools</c>、Profile = <c>binaries/tools/profile</c>
        /// (Sharpmake の CommonProject.CookToolsTargetPath と同じ規則)。
        /// </summary>
        public static string? CookToolsDir =>
            ToolsDir == null ? null
            : CookToolsConfiguration == NativeConfiguration.Debug ? ToolsDir
            : Path.Combine(ToolsDir, FolderOf(CookToolsConfiguration));

        /// <summary>ツールが見つからないときのエラー文(構成と直し方を含める)。</summary>
        public static string MissingToolMessage(string fileName) =>
            $"{fileName} not found for the {CookToolsConfiguration} cook tools ({CookToolsDir ?? "<engine>/binaries/tools"}). "
            + $"Build the {CookToolsConfiguration} configuration (its full build also builds the cook tools), "
            + $"or switch with Preferences > Runtime > Cook tools configuration (editor) / zen {CookToolsConfigurationOption} debug|profile (CLI).";

        /// <summary>
        /// エンジンのルート(<c>Engine/</c> = binaries/tools の 2 つ上。見つからなければ null)。プラグインの解決結果
        /// (Intermediate/Plugins/ResolvedPlugins.json)とプラグインのフォルダ(Plugins/)はここから引く。
        /// </summary>
        public static string? EngineRootDir => ToolsDir is { } tools ? Directory.GetParent(tools)?.Parent?.FullName : null;

        /// <summary>
        /// cook 用ホストツール(<see cref="CookToolsDir"/> 配下)の絶対パス(存在すれば返す。無ければ null)。
        /// 見つからなくても別の構成へは黙って替えない(呼び出し側が <see cref="MissingToolMessage"/> で失敗する)。
        /// </summary>
        public static string? ResolveTool(string fileName)
        {
            string? directory = CookToolsDir;
            if (directory == null)
            {
                return null;
            }
            string path = Path.Combine(directory, fileName);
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

            // target(プラットフォーム|構成|ツールチェーン)はハッシュに入れる。構成も入れる理由: エンジンは /fp:fast でビルドされており、
            // Debug と Profile で cook の出力(特にメッシュ)が最後のビットで変わる(`zen bench cook-determinism` で確認。
            // EditorPerfMeasurement.md §9)。普段は全員 Profile のツールで cook するので鍵は割れない。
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
