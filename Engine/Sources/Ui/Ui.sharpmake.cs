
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

        // Debug=DLL / 非Debug=モノリシックLib。
        protected override string ModuleApiName => "UI";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPrivateDependency<RhiProject>(target);
            conf.AddPrivateDependency<RenderCoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<AppCoreProject>(target);
            conf.AddPublicDependency<ImGuiProject>(target);
        }
    }
}
