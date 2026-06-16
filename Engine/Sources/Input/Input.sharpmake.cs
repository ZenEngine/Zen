namespace Zen
{
    using System.IO;

    [Sharpmake.Generate]
    public class InputProject : CommonProject
    {
        public InputProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Input";
        }

        protected override string ModuleApiName => "INPUT";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);
            conf.AddPublicDependency<AppCoreProject>(target);
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            conf.AddPrivateDependency<GameInputProject>(target);
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/../../Thirdparty/Windows/GameInput/native/include");
            conf.LibraryPaths.Add(Path.Combine(GameInputProject.GameInputRootPath, "lib", "x64"));
            conf.LibraryFiles.Add("GameInput.lib");
        }
    }
}
