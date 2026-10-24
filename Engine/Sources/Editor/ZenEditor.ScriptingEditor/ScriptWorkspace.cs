using System;
using System.IO;
using System.Text;
using ZenEditor.Core;

namespace ZenEditor.ScriptingEditor
{
    /// <summary>
    /// C# ゲームスクリプトの IDE ワークスペース(Scripts/ の csproj + sln)を規約レイアウトで用意する。
    /// スクリプトを開く/ビルドする側(<see cref="ScriptingContribution"/> /
    /// <see cref="CSharpScriptEditorProvider"/>)が共用する。既存の手書き csproj/sln は尊重する
    /// (Sandbox 等)。
    /// </summary>
    internal static class ScriptWorkspace
    {
        /// <summary>
        /// csproj と sln を(無ければ)生成し、IDE で開くべきワークスペース(slnx/sln、無ければ csproj)の
        /// 実パスを返す。プロジェクト未オープンなら null。
        /// </summary>
        public static string? EnsureWorkspace()
        {
            if (!EditorPaths.HasProject)
            {
                return null;
            }
            string scriptsDir = EditorPaths.ProjectScriptsDir;
            Directory.CreateDirectory(scriptsDir);
            EnsureProject(scriptsDir);
            EnsureSolution(scriptsDir);
            return FindWorkspace();
        }

        /// <summary>IDE で開くべき既存ワークスペース(slnx/sln、無ければ csproj)。無ければ null。</summary>
        public static string? FindWorkspace()
        {
            string scriptsDir = EditorPaths.ProjectScriptsDir;
            if (string.IsNullOrEmpty(scriptsDir) || !Directory.Exists(scriptsDir))
            {
                return null;
            }
            return FindFirst(scriptsDir, "*.slnx") ?? FindFirst(scriptsDir, "*.sln") ?? FindCsproj();
        }

        /// <summary>Scripts/ の csproj(ビルド対象)。無ければ null。</summary>
        public static string? FindCsproj()
        {
            string dir = EditorPaths.ProjectScriptsDir;
            return string.IsNullOrEmpty(dir) || !Directory.Exists(dir) ? null : FindFirst(dir, "*.csproj");
        }

        /// <summary>指定の実パスが Scripts/ 配下(=Game csproj の SDK glob が拾う範囲)か。</summary>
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

        /// <summary>Scripts/ に csproj が無ければ規約レイアウトで生成する(出力=Project/Binaries/Managed/Game.dll)。</summary>
        public static void EnsureProject(string scriptsDir)
        {
            if (FindFirst(scriptsDir, "*.csproj") != null)
            {
                return; // 既存プロジェクトを尊重(Sandbox の手書き csproj 等)
            }
            string projectName = Path.GetFileName(EditorPaths.ProjectDir.TrimEnd('/', '\\'));
            string zenManagedDll = Path.Combine(EditorPaths.EngineDir, "binaries", "managed", "ZenManaged.dll");
            string hintPath = Path.GetRelativePath(scriptsDir, zenManagedDll);
            string analyzerDll = Path.Combine(
                EditorPaths.EngineDir, "binaries", "managed", "analyzers", "ZenManaged.SourceGen.dll");
            string analyzerPath = Path.GetRelativePath(scriptsDir, analyzerDll);
            string csproj =
                $"""
                <Project Sdk="Microsoft.NET.Sdk">

                  <PropertyGroup>
                    <TargetFramework>net10.0</TargetFramework>
                    <Nullable>enable</Nullable>
                    <ImplicitUsings>enable</ImplicitUsings>
                    <AssemblyName>Game</AssemblyName>
                    <RootNamespace>Game</RootNamespace>
                    <OutDir>$(MSBuildThisFileDirectory)..\Binaries\Managed\</OutDir>
                    <AppendTargetFrameworkToOutputPath>false</AppendTargetFrameworkToOutputPath>
                    <DebugType>portable</DebugType>
                  </PropertyGroup>

                  <ItemGroup>
                    <Reference Include="ZenManaged">
                      <HintPath>{hintPath}</HintPath>
                      <Private>false</Private>
                    </Reference>
                    <!-- スクリプト登録の source generator(reflection-free 化)。無くても動く(ランタイムが
                         reflection フォールバック+警告)が、付けるのが正規。 -->
                    <Analyzer Include="{analyzerPath}" />
                  </ItemGroup>

                </Project>
                """;
            File.WriteAllText(Path.Combine(scriptsDir, projectName + ".Game.csproj"), csproj,
                new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));
        }

        /// <summary>
        /// Scripts/ に sln(x) が無ければ、csproj を 1 つ参照する最小の sln を生成する。
        /// 単体 .cs のシェル起動と違い、sln 経由で開けば IDE がプロジェクトコンテキスト
        /// (IntelliSense/ビルド)を持てる。
        /// </summary>
        public static void EnsureSolution(string scriptsDir)
        {
            if (FindFirst(scriptsDir, "*.slnx") != null || FindFirst(scriptsDir, "*.sln") != null)
            {
                return; // 既存ソリューションを尊重
            }
            string? csproj = FindFirst(scriptsDir, "*.csproj");
            if (csproj == null)
            {
                return;
            }
            string projectFile = Path.GetFileName(csproj);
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
            File.WriteAllText(Path.Combine(scriptsDir, projectName + ".sln"), sln,
                new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));
        }

        private static string? FindFirst(string directory, string pattern)
        {
            foreach (string file in Directory.EnumerateFiles(directory, pattern))
            {
                return file;
            }
            return null;
        }
    }
}
