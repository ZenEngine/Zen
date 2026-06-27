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

            conf.EventPreBuild.Add(
                "set DOTNET_CLI_UI_LANGUAGE=en && set VSLANG=1033 && dotnet build \"[project.SharpmakeCsPath]\\..\\ZenShaderBuild\\ZenShaderBuild.csproj\""
                + " -c [target.Optimization]"
                + " -p:ZenShaderBuildOutputDir=\"[conf.TargetPath]\""
                + " -nologo -v:q");
        }
    }
}
