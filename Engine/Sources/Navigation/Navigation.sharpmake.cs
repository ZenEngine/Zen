namespace Zen
{
    // ナビゲーションメッシュ(Recast で構築・Detour でクエリ)。World/Entity は知らない(結線は N2 の
    // NavigationIntegration)。Recast/Detour の型は Private に閉じ込め、公開ヘッダには出さない
    // (Jolt と同じ流儀。設計 = Docs/Design/Navigation.md)。
    [Sharpmake.Generate]
    public class NavigationProject : CommonProject
    {
        public NavigationProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Navigation";
        }

        protected override string ModuleApiName => "NAVIGATION";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            // 公開ヘッダは zen の数学型とコンテナだけを使う。
            conf.AddPublicDependency<CoreProject>(target);
            conf.AddPrivateDependency<RecastNavigationProject>(target);
        }
    }
}
