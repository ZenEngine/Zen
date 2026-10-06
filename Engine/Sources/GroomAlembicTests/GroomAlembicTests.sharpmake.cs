using Sharpmake;

namespace Zen
{
    // GroomAlembic のテスト。テストの中で Alembic の書き込み API を使って .abc を作るので、本 exe も例外を有効にする。
    [Sharpmake.Generate]
    public class GroomAlembicTestsProject : CommonProject
    {
        public GroomAlembicTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "GroomAlembicTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<GroomAlembicProject>(target);
            conf.AddPrivateDependency<GroomCookProject>(target);
            conf.AddPrivateDependency<AlembicProject>(target);   // テストの .abc を書く
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<TestingProject>(target);   // TempDirectory
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            // Alembic の書き込み API は例外を使う。
            conf.Defines.Remove("_HAS_EXCEPTIONS=0");
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Exceptions.Enable);
        }
    }
}
