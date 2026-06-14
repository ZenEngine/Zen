
namespace Zen
{
    [Sharpmake.Generate]
    public class UiProject : CommonProject
    {
        public UiProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Ui";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPrivateDependency<RhiProject>(target);
            conf.AddPrivateDependency<RenderCoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            // これおかしいかも？
            conf.AddPrivateDependency<AppCoreProject>(target);
            conf.AddPublicDependency<ImGuiProject>(target);
        }
    }
}
