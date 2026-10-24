using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class ZenHeaderToolProject : CommonProject
    {
        public ZenHeaderToolProject()
        {
            // C# リフレクションコード生成器。ヘッダを解析して *.gen.h/.cpp を吐く host tool。
            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "HeaderTool";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Utility;
            conf.SourceFilesBuildExcludeRegex.Add(@".*");
            UseHostToolsTargetPath(conf);

            // host tools はプラットフォーム別(tools\win64)へ出す。呼び出し側はこのパスを期待する。
            conf.EventPreBuild.Add(
                "set DOTNET_CLI_UI_LANGUAGE=en && set VSLANG=1033 && dotnet build \"[project.SharpmakeCsPath]\\ZenHeaderTool.csproj\""
                + " -c [target.Optimization]"
                + " -p:ZenHeaderToolOutputDir=\"[conf.TargetPath]\\win64\""
                + " -nologo -v:q");
        }
    }
}
