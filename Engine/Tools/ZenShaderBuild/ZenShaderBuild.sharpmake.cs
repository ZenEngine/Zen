using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class ZenShaderBuildProject : CommonProject
    {
        public ZenShaderBuildProject()
        {
            // C# build driver. It owns build graph, cache, incremental checks, and job scheduling.
            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "ShaderBuild";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Utility;
            conf.SourceFilesBuildExcludeRegex.Add(@".*");
            UseHostToolsTargetPath(conf);
            conf.AddPrivateDependency<ZenShaderCompilerProject>(
                target,
                DependencySetting.OnlyBuildOrder);

            conf.EventPreBuild.Add(
                "set DOTNET_CLI_UI_LANGUAGE=en && set VSLANG=1033 && dotnet build \"[project.SharpmakeCsPath]\\ZenShaderBuild.csproj\""
                + " -c [target.Optimization]"
                + " -p:ZenShaderBuildOutputDir=\"[conf.TargetPath]\""
                + " -nologo -v:q");
        }
    }
}

