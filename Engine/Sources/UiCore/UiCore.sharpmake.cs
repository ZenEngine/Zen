
namespace Zen
{
    [Sharpmake.Generate]
    public class UiCoreProject : CommonProject
    {
        public UiCoreProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "UiCore";
        }

        // Debug=DLL / 非Debug=モノリシックLib。
        protected override string ModuleApiName => "UICORE";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);
            // 入力イベント型(InputTypes/InputReply)のみ使用する。RHI/ImGui/Engine へは依存しない
            // (ウィジェットツリー・レイアウト・binding・アニメはヘッドレスでテスト可能に保つ)。
            conf.AddPublicDependency<AppCoreProject>(target);
        }
    }
}
