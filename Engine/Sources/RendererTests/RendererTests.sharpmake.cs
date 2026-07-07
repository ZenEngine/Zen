using Sharpmake;

namespace Zen
{
    // Renderer の単体テスト(GoogleTest)。まずはシャドウのカスケードフィット(純関数)を検証する。
    [Sharpmake.Generate]
    public class RendererTestsProject : CommonProject
    {
        public RendererTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "RendererTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            // ShadowCascadeFit は Renderer の Private ヘッダ。FitCascades は ZNRENDERER_API でエクスポート済み。
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/../Renderer/Private");

            conf.AddPrivateDependency<RendererProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);

            // 各 .cpp が独立(匿名名前空間のヘルパー)のため Unity ビルドを無効化する。
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
