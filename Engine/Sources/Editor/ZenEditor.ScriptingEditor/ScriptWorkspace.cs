using System;
using System.IO;
using System.Text;
using ZenEditor.Core;

namespace ZenEditor.ScriptingEditor
{
    /// <summary>
    /// C# ゲームスクリプトの IDE ワークスペース(csproj + sln + Directory.Build.props)を規約レイアウトで用意する。
    /// スクリプトを開く/ビルドする側(<see cref="ScriptingContribution"/> /
    /// <see cref="CSharpScriptEditorProvider"/>)が共用する。既存の手書き csproj/sln は尊重する(Sandbox 等)。
    ///
    /// <para>レイアウト(Unity と同じ「ソースの置き場にはソースだけ」。Docs/Design/GameplayScriptingModel.md §6.1):</para>
    /// <code>
    /// &lt;Project&gt;/
    ///   &lt;Name&gt;.Game.csproj        … Scripts/**/*.cs を明示 glob で拾う(既定 glob は切る)
    ///   &lt;Name&gt;.Game.sln
    ///   Directory.Build.props       … エンジン生成。obj を Intermediate/Scripts/&lt;csproj 名&gt;/obj/ へ
    ///   Scripts/**/*.cs             … Content Browser の /Scripts マウント(ソースだけが見える)
    ///   Binaries/Managed/Game.dll   … 出力(ランタイムが watch してホットリロード)
    ///   Intermediate/Scripts/…/obj/ … 中間物
    /// </code>
    /// 以前のレイアウト(csproj/sln が Scripts/ の中)は読み取りだけ互換(見つかればそれを使う。新規生成はしない)。
    /// </summary>
    internal static class ScriptWorkspace
    {
        /// <summary>エンジンが生成したファイルの印(これが無いファイルはユーザーの物として上書きしない)。</summary>
        private const string GeneratedMarker = "zen-generated: ScriptWorkspace";

        /// <summary>
        /// csproj / sln / Directory.Build.props を(無ければ)生成し、IDE で開くべきワークスペース(slnx/sln、無ければ csproj)の
        /// 実パスを返す。プロジェクト未オープンなら null。
        /// </summary>
        public static string? EnsureWorkspace()
        {
            if (!EditorPaths.HasProject)
            {
                return null;
            }
            string projectDir = EditorPaths.ProjectDir;
            string scriptsDir = EditorPaths.ProjectScriptsDir;
            Directory.CreateDirectory(scriptsDir);
            EnsureDirectoryBuildProps(projectDir);
            EnsureProject(projectDir, scriptsDir);
            EnsureSolution(projectDir);
            return FindWorkspace();
        }

        /// <summary>IDE で開くべき既存ワークスペース(slnx/sln、無ければ csproj)。無ければ null。</summary>
        public static string? FindWorkspace()
        {
            foreach (string dir in SearchDirs())
            {
                string? found = FindFirst(dir, "*.slnx") ?? FindFirst(dir, "*.sln");
                if (found != null)
                {
                    return found;
                }
            }
            return FindCsproj();
        }

        /// <summary>ゲームスクリプトの csproj(ビルド対象)。プロジェクト直下、無ければ旧レイアウトの Scripts/。無ければ null。</summary>
        public static string? FindCsproj()
        {
            foreach (string dir in SearchDirs())
            {
                string? found = FindFirst(dir, "*.csproj");
                if (found != null)
                {
                    return found;
                }
            }
            return null;
        }

        /// <summary>指定の実パスが Scripts/ 配下(=Game csproj の glob が拾う範囲)か。</summary>
        public static bool Contains(string realPath)
        {
            string scriptsDir = EditorPaths.ProjectScriptsDir;
            if (string.IsNullOrEmpty(scriptsDir))
            {
                return false;
            }
            string full = Path.GetFullPath(realPath);
            string root = Path.GetFullPath(scriptsDir + Path.DirectorySeparatorChar);
            return full.StartsWith(root, StringComparison.OrdinalIgnoreCase);
        }

        /// <summary>csproj / sln を探す場所。プロジェクト直下(正)→ Scripts/(旧レイアウトの互換)。</summary>
        private static string[] SearchDirs()
        {
            if (!EditorPaths.HasProject)
            {
                return Array.Empty<string>();
            }
            return [EditorPaths.ProjectDir, EditorPaths.ProjectScriptsDir];
        }

        /// <summary>
        /// プロジェクト直下の Directory.Build.props(エンジン生成)。obj を Scripts/ の外(Intermediate)へ出す。
        /// BaseIntermediateOutputPath は SDK の props より前に決まっていないと効かないので csproj ではなくここに置く。
        /// ユーザーの設定は隣の Directory.Build.user.props(あれば取り込む)。印の無いファイルはユーザーの物として触らない。
        /// </summary>
        public static void EnsureDirectoryBuildProps(string projectDir)
        {
            string path = Path.Combine(projectDir, "Directory.Build.props");
            string content =
                $"""
                <Project>
                  <!-- {GeneratedMarker}(Zen エディタが生成。版上げで上書きされる。自分の設定は Directory.Build.user.props へ) -->
                  <PropertyGroup>
                    <!-- 中間物(obj)を Scripts/ の外へ。Scripts/ はソースだけ(Content Browser の /Scripts マウント) -->
                    <BaseIntermediateOutputPath>$(MSBuildThisFileDirectory)Intermediate\Scripts\$(MSBuildProjectName)\obj\</BaseIntermediateOutputPath>
                    <MSBuildProjectExtensionsPath>$(BaseIntermediateOutputPath)</MSBuildProjectExtensionsPath>
                  </PropertyGroup>
                  <Import Project="$(MSBuildThisFileDirectory)Directory.Build.user.props" Condition="Exists('$(MSBuildThisFileDirectory)Directory.Build.user.props')" />
                </Project>

                """;
            if (File.Exists(path))
            {
                string existing = File.ReadAllText(path);
                if (!existing.Contains(GeneratedMarker, StringComparison.Ordinal) || existing == content)
                {
                    return; // ユーザーの物(印なし)は尊重 / 同じ内容なら触らない(mtime を動かさない)
                }
            }
            File.WriteAllText(path, content, new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));
        }

        /// <summary>
        /// csproj が無ければプロジェクト直下に規約レイアウトで生成する(出力=Project/Binaries/Managed/Game.dll)。
        /// csproj はプロジェクト直下にあるので SDK の既定 glob(csproj のフォルダ以下の全ファイル)は切り、Scripts/**/*.cs だけを拾う
        /// (Assets/ や Saved/ を走査させない)。
        /// </summary>
        public static void EnsureProject(string projectDir, string scriptsDir)
        {
            if (FindCsproj() != null)
            {
                return; // 既存プロジェクトを尊重(Sandbox の手書き csproj・旧レイアウト等)
            }
            string projectName = Path.GetFileName(projectDir.TrimEnd('/', '\\'));
            string managedDir = Path.Combine(EditorPaths.EngineDir, "binaries", "managed");
            string managedRelative = Path.GetRelativePath(projectDir, managedDir).TrimEnd('\\', '/') + "\\";
            string scriptsRelative = Path.GetRelativePath(projectDir, scriptsDir).Replace('\\', '/').TrimEnd('/');
            string csproj =
                $"""
                <Project Sdk="Microsoft.NET.Sdk">

                  <!-- {projectName} のゲームスクリプト(C#)。Zen-Entry は Binaries/Managed/Game.dll を読み、ビルドするとホットリロードされる。
                       obj は Directory.Build.props が Intermediate/Scripts/ へ出す(Scripts/ にはソースだけを置く)。 -->
                  <PropertyGroup>
                    <TargetFramework>net10.0</TargetFramework>
                    <Nullable>enable</Nullable>
                    <ImplicitUsings>enable</ImplicitUsings>
                    <AssemblyName>Game</AssemblyName>
                    <RootNamespace>Game</RootNamespace>
                    <OutDir>$(MSBuildThisFileDirectory)Binaries\Managed\</OutDir>
                    <AppendTargetFrameworkToOutputPath>false</AppendTargetFrameworkToOutputPath>
                    <DebugType>portable</DebugType>
                    <!-- csproj はプロジェクト直下なので既定の glob(配下の全ファイル)は使わず、Scripts/ だけをコンパイルする -->
                    <EnableDefaultItems>false</EnableDefaultItems>
                    <!-- ZenManaged の参照元。/p:ZenManagedDir=... で上書き可 -->
                    <ZenManagedDir Condition="'$(ZenManagedDir)' == ''">$(MSBuildThisFileDirectory){managedRelative}</ZenManagedDir>
                  </PropertyGroup>

                  <ItemGroup>
                    <Compile Include="{scriptsRelative}/**/*.cs" />
                  </ItemGroup>

                  <ItemGroup>
                    <!-- エンジンのスクリプト API。ランタイムが常駐ロード済みなので出力へはコピーしない(Private=false) -->
                    <Reference Include="ZenManaged">
                      <HintPath>$(ZenManagedDir)ZenManaged.dll</HintPath>
                      <Private>false</Private>
                    </Reference>
                    <!-- スクリプト登録の source generator(reflection-free 化)。無くても動く(ランタイムが
                         reflection フォールバック+警告)が、付けるのが正規。 -->
                    <Analyzer Include="$(ZenManagedDir)analyzers\ZenManaged.SourceGen.dll" />
                  </ItemGroup>

                </Project>

                """;
            File.WriteAllText(Path.Combine(projectDir, projectName + ".Game.csproj"), csproj,
                new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));
        }

        /// <summary>
        /// sln(x) が無ければ、csproj を 1 つ参照する最小の sln をプロジェクト直下に生成する。
        /// 単体 .cs のシェル起動と違い、sln 経由で開けば IDE がプロジェクトコンテキスト(IntelliSense/ビルド)を持てる。
        /// IDE の作業ファイル(.vs / .idea / *.suo)は sln の隣にできるので、Scripts/ の外に置く意味もある。
        /// </summary>
        public static void EnsureSolution(string projectDir)
        {
            foreach (string dir in SearchDirs())
            {
                if (FindFirst(dir, "*.slnx") != null || FindFirst(dir, "*.sln") != null)
                {
                    return; // 既存ソリューションを尊重
                }
            }
            string? csproj = FindCsproj();
            if (csproj == null)
            {
                return;
            }
            string projectFile = Path.GetRelativePath(projectDir, csproj).Replace('/', '\\');
            string projectName = Path.GetFileNameWithoutExtension(csproj);
            string projectGuid = Guid.NewGuid().ToString("B").ToUpperInvariant(); // 生成は一度きり(以後このファイルが正)
            string sln =
                $$"""
                Microsoft Visual Studio Solution File, Format Version 12.00
                # Visual Studio Version 17
                Project("{9A19103F-16F7-4668-BE54-9A1E7A4F7556}") = "{{projectName}}", "{{projectFile}}", "{{projectGuid}}"
                EndProject
                Global
                	GlobalSection(SolutionConfigurationPlatforms) = preSolution
                		Debug|Any CPU = Debug|Any CPU
                		Release|Any CPU = Release|Any CPU
                	EndGlobalSection
                	GlobalSection(ProjectConfigurationPlatforms) = postSolution
                		{{projectGuid}}.Debug|Any CPU.ActiveCfg = Debug|Any CPU
                		{{projectGuid}}.Debug|Any CPU.Build.0 = Debug|Any CPU
                		{{projectGuid}}.Release|Any CPU.ActiveCfg = Release|Any CPU
                		{{projectGuid}}.Release|Any CPU.Build.0 = Release|Any CPU
                	EndGlobalSection
                EndGlobal

                """;
            File.WriteAllText(Path.Combine(projectDir, projectName + ".sln"), sln,
                new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));
        }

        private static string? FindFirst(string directory, string pattern)
        {
            if (string.IsNullOrEmpty(directory) || !Directory.Exists(directory))
            {
                return null;
            }
            foreach (string file in Directory.EnumerateFiles(directory, pattern))
            {
                return file;
            }
            return null;
        }
    }
}
