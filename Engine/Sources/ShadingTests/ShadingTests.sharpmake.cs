namespace Zen
{
    // シェーディング(BRDF)の数値テスト(GoogleTest)。
    // 出荷シェーダの ZnShaders.Shading.Brdf を GPU 上でそのまま積分し、
    // ホワイトファーネス/エネルギー保存を数値で固定する。絵は出さない。
    [Sharpmake.Generate]
    public class ShadingTestsProject : CommonProject
    {
        public ShadingTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "ShadingTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            EnableSharedPch(conf);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<RhiProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);

            // テストは各.cppが独立(匿名名前空間のヘルパーを持つ)ため、Unityビルドを無効化する。
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
