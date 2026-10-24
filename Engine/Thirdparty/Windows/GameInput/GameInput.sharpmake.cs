using Sharpmake;
using System.IO;

namespace Zen
{
    [Sharpmake.Export]
    public class GameInputProject : CommonProject
    {
        public static readonly string GameInputRootPath = @"[project.SharpmakeCsPath]/native";

        public GameInputProject()
        {
            // Windows 専用(GameInput)。Linux クロスには含めない。
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "GameInput";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            conf.IncludeSystemPaths.Add(Path.Combine(GameInputRootPath, "include"));
            conf.LibraryPaths.Add(Path.Combine(GameInputRootPath, "lib", "x64"));
            conf.LibraryFiles.Add("GameInput.lib");
        }
    }
}
