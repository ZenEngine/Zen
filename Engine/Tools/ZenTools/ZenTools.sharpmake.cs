using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class ZenToolsProject : CommonProject
    {
        public ZenToolsProject()
        {
            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "ZenTools";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Utility;
            conf.SourceFilesBuildExcludeRegex.Add(@".*");
            UseHostToolsTargetPath(conf);

            conf.AddPrivateDependency<TextureCookerProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<ZenShaderCompilerProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<Fbx2AssetProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<MeshCookHostProject>(
                target,
                DependencySetting.OnlyBuildOrder);

            // .NET ツールは Debug/Release の2構成しか持たない。エンジン構成(Debug/Profile/Retail/Asan)を
            // Debug→Debug、それ以外(最適化系)→Release にマップする(Profile/Retail/Asan という .NET 構成は無いため)。
            string dotnetConfig = target.Optimization == Optimization.Debug ? "Debug" : "Release";

            conf.EventPreBuild.Add(
                "set DOTNET_CLI_UI_LANGUAGE=en && set VSLANG=1033 && dotnet build \"[project.SharpmakeCsPath]\\..\\ZenShaderBuild\\ZenShaderBuild.csproj\""
                + " -c " + dotnetConfig
                + " -p:ZenShaderBuildOutputDir=\"[conf.TargetPath]\""
                + " -nologo -v:q");

            // ZenHeaderTool(リフレクションコード生成器)も host tools へビルドする。
            conf.EventPreBuild.Add(
                "set DOTNET_CLI_UI_LANGUAGE=en && set VSLANG=1033 && dotnet build \"[project.SharpmakeCsPath]\\..\\ZenHeaderTool\\ZenHeaderTool.csproj\""
                + " -c " + dotnetConfig
                + " -p:ZenHeaderToolOutputDir=\"[conf.TargetPath]\""
                + " -nologo -v:q");
        }
    }
}
