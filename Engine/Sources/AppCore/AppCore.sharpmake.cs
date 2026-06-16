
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

        // Debug=DLL / 非Debug=モノリシックLib。
        protected override string ModuleApiName => "APPCORE";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);
            // AppCore(HAL)はImGuiに依存しない。入力はIWindowEventListenerでプラットフォーム
            // 非依存に発行し、ImGuiへの変換は上位のUiモジュールが行う。
        }
    }
}