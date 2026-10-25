
namespace Zen
{
    // RHIの単体テスト(GoogleTest)。デバイス生成・バッファ往復・レンダーパスのクリア検証など。
    // レンダリング結果はSaved/RhiTests/にPNG保存される(将来FLIPで差分評価する土台)。
    [Sharpmake.Generate]
    public class RhiTestsProject : CommonProject
    {
        public RhiTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "RhiTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            EnableSharedPch(conf);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<RhiProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.AddPrivateDependency<StbProject>(target);

            // テストは各.cppが独立(匿名名前空間のヘルパーを持つ)ため、Unityビルドを無効化する。
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);

            // 例外(有効)/RTTI(無効)はエンジン既定のまま。GoogleTestライブラリも同じ設定でビルドされるため、
            // GTEST_HAS_EXCEPTIONS/RTTIの整合が取れる(片方だけ変えるとODR不一致になる)。
        }
    }
}
