
namespace Zen
{
    [Sharpmake.Generate]
    public class AppCoreProject : CommonProject
    {
        public AppCoreProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "AppCore";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);
            // WndProcでImGuiの入力ハンドラ(imgui_impl_win32)を呼ぶため。
            conf.AddPrivateDependency<ImGuiProject>(target);
        }
    }
}