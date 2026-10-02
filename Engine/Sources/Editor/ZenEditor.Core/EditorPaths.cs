using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core
{
    /// <summary>
    /// エディタの<b>ディレクトリ・レイアウト</b>を決める static ファサード(UE <c>FPaths</c> 相当)。
    /// 「エンジン同梱(= インストール/exe 相対)」と「プロジェクト(= .znproj 相対)」の2系統を分けて持つ。
    /// 起動時(App/CLI)に <see cref="Configure"/> / <see cref="ConfigureForProject"/> で一度構成し、
    /// 以後はどこからでも static に参照する。未構成でもエンジン直下フォールバックで解決する。
    ///
    /// シリアライズされるのは版数だけ(<see cref="ZenProject"/> = DTO)で、レイアウトはここに分離する。
    /// アセットの仮想⇔実マウントは下流の <see cref="Assets.IContentMount"/> が持ち、本型はその根
    /// (<see cref="ContentRoots"/>)を供給するだけ(レイアウトの単一の真実)。
    /// </summary>
    public static class EditorPaths
    {
        // レイアウトを定義する固定の名前(プロジェクト/エンジン直下の相対)。
        public const string ContentFolder = "Assets";
        public const string SavedFolder = "Saved";
        public const string ConfigFolder = "Config";
        public const string IntermediateFolder = "Intermediate";
        public const string ScriptsFolder = "Scripts";

        /// <summary>コンテンツの仮想ルート(固定)。</summary>
        public const string ContentVirtualRoot = "/Game";

        /// <summary>C# スクリプトの仮想ルート(固定)。実体は ProjectDir/Scripts(生 .cs=非 znasset)。</summary>
        public const string ScriptsVirtualRoot = "/Scripts";

        // 起動時に一度構成する状態(未構成の既定: エンジン= exe 直下、プロジェクト= 無し)。
        private static string _engineDir = PathHelper.Normalize(AppContext.BaseDirectory);
        private static string _projectDir = string.Empty;
        private static string _projectFile = string.Empty;

        /// <summary>エンジン基準とプロジェクトディレクトリを直接与えて構成する(起動時に一度)。</summary>
        public static void Configure(string engineDir, string projectDir)
        {
            _engineDir = PathHelper.Normalize(engineDir);
            _projectDir = string.IsNullOrEmpty(projectDir) ? string.Empty : PathHelper.Normalize(projectDir);
        }

        /// <summary>.znproj の実パスからプロジェクト相対レイアウトを構成する(ファイルが無ければプロジェクト無し)。</summary>
        public static void ConfigureForProject(string engineDir, string projectFilePath)
        {
            string projectDir = !string.IsNullOrEmpty(projectFilePath) && File.Exists(projectFilePath)
                ? Path.GetDirectoryName(Path.GetFullPath(projectFilePath)) ?? string.Empty
                : string.Empty;
            Configure(engineDir, projectDir);
            _projectFile = projectDir.Length > 0 ? PathHelper.Normalize(Path.GetFullPath(projectFilePath)) : string.Empty;
        }

        /// <summary>エンジン/エディタ同梱物の基準(exe のあるディレクトリ)。</summary>
        public static string EngineDir => _engineDir;

        /// <summary>プロジェクト(.znproj)の在るディレクトリ。空 = プロジェクト未ロード。</summary>
        public static string ProjectDir => _projectDir;

        public static bool HasProject => !string.IsNullOrEmpty(_projectDir);

        /// <summary>起動に使った .znproj の絶対パス(プロジェクト無しなら空)。子プロセス起動時にそのまま渡す。</summary>
        public static string ProjectFile => _projectFile;

        // ===== エンジン相対(インストール同梱) =====

        // ===== プロジェクト相対 =====
        // 書込み系(Saved/Config)はプロジェクト未ロード時にエンジン直下へフォールバックして安全に解決する。
        private static string WritableBase => HasProject ? _projectDir : _engineDir;

        /// <summary>プロジェクトのコンテンツ実フォルダ(ProjectDir/Assets)。プロジェクト無しは空。</summary>
        public static string ProjectContentDir => HasProject ? PathHelper.Combine(_projectDir, ContentFolder) : string.Empty;

        /// <summary>書き出し/ユーザ状態の保存先(Project/Saved。未ロードは Engine/Saved)。</summary>
        public static string SavedDir => PathHelper.Combine(WritableBase, SavedFolder);

        /// <summary>プロジェクト設定の置き場(Project/Config。未ロードは Engine/Config)。</summary>
        public static string ConfigDir => PathHelper.Combine(WritableBase, ConfigFolder);

        /// <summary>ビルド生成物の置き場(Project/Intermediate。未ロードは Engine/Intermediate)。
        /// 再生成可能な中間生成物(リフレクションスキーマ等)。Saved(揮発実行物)とは区別する。</summary>
        public static string IntermediateDir => PathHelper.Combine(WritableBase, IntermediateFolder);

        private static string? _cookCacheDirOverride;

        /// <summary>
        /// cook のキャッシュ置き場の基準(この下に <c>Cooked</c> / <c>DerivedCache</c>)。既定 = <see cref="IntermediateDir"/>。
        /// cook の成果物・記録・派生キャッシュはすべてここ基準で引く(<c>IntermediateDir</c> を直接使わない)。
        /// リフレクションスキーマ・AssetIndex など cook 以外は <see cref="IntermediateDir"/> のまま。
        /// </summary>
        public static string CookCacheDir =>
            _cookCacheDirOverride ?? CookCacheDirFromEnvironment() ?? IntermediateDir;

        /// <summary>cook のキャッシュ置き場を外から指定する環境変数(子プロセスで別の置き場へ cook させる用。例: cook の決定性検査)。</summary>
        public const string CookCacheDirVariable = "ZEN_COOK_CACHE_DIR";

        private static string? CookCacheDirFromEnvironment()
        {
            string? value = Environment.GetEnvironmentVariable(CookCacheDirVariable);
            return string.IsNullOrWhiteSpace(value) ? null : PathHelper.Normalize(Path.GetFullPath(value.Trim()));
        }

        /// <summary>
        /// cook のキャッシュ置き場をプロセス全体で差し替える(null で既定へ戻す)。ベンチの <c>--cold</c> が空の一時フォルダへ
        /// 向けるために使う(既存のキャッシュを触らずに未 cook の状態を測る。EditorPerfMeasurement.md §3.1)。
        /// </summary>
        public static void OverrideCookCacheDir(string? directory) =>
            _cookCacheDirOverride = string.IsNullOrEmpty(directory) ? null : PathHelper.Normalize(Path.GetFullPath(directory));

        /// <summary>リフレクションスキーマ(C++ SchemaDump 出力)のパス。Intermediate/Reflection/schema.json。</summary>
        public static string ReflectionSchemaFile =>
            PathHelper.Combine(PathHelper.Combine(IntermediateDir, "Reflection"), "schema.json");

        /// <summary>C# スクリプト型スキーマ(ランタイムの ZenManaged が起動時に出力)のパス。
        /// 無ければスクリプト型なしで起動する(任意ファイル)。Intermediate/Reflection/scripts.schema.json。</summary>
        public static string ScriptSchemaFile =>
            PathHelper.Combine(PathHelper.Combine(IntermediateDir, "Reflection"), "scripts.schema.json");

        /// <summary>C# ゲームスクリプト(.cs + csproj)の置き場(ProjectDir/Scripts)。プロジェクト無しは空。</summary>
        public static string ProjectScriptsDir => HasProject ? PathHelper.Combine(_projectDir, ScriptsFolder) : string.Empty;

        /// <summary>ゲームスクリプトアセンブリの規約パス(ProjectDir/Binaries/Managed/Game.dll)。
        /// ランタイムの scripts オプション/ZenManaged の schema 出力導出と一致させること。プロジェクト無しは空。</summary>
        public static string ProjectGameAssemblyFile => HasProject
            ? PathHelper.Combine(PathHelper.Combine(PathHelper.Combine(_projectDir, "Binaries"), "Managed"), "Game.dll")
            : string.Empty;

        /// <summary>Saved 配下のサブディレクトリ(Cooked / CookDebug 等)のパス。書込み側がディレクトリを作る。</summary>
        public static string SavedSubDir(string name) => PathHelper.Combine(SavedDir, name);

        /// <summary>コンテンツマウントの根(仮想 /Game → Assets、/Scripts → Scripts)。プロジェクト無しは空。
        /// /Scripts の実ディレクトリは ScriptingContribution が起動時(初回スキャン前)に掘る
        /// (ContentDatabase は存在しないルートを scan/watch とも安全にスキップする)。</summary>
        public static IReadOnlyList<PathPair> ContentRoots =>
            HasProject
                ? new[]
                {
                    new PathPair { RootPath = ContentVirtualRoot, ContentPath = ProjectContentDir },
                    new PathPair { RootPath = ScriptsVirtualRoot, ContentPath = ProjectScriptsDir },
                }
                : Array.Empty<PathPair>();
    }
}
