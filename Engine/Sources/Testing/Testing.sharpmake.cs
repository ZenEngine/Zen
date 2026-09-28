using Sharpmake;

namespace Zen
{
    // テストモジュール専用の共有ヘッダ置き場(ビルド成果物なし)。ZenTestPCH.h のように
    // 「テストだけが使う / gtest に依存する」ヘッダはここに置く。エンジン本体のモジュール
    // (Core 等)の公開面に gtest 依存を持ち込まないための隔離が目的。
    //
    // [Sharpmake.Export] なので vcxproj は生成されず、依存側に include パスだけを伝播する。
    // gtest 本体(include パス + lib)は利用側が従来どおり GoogleTestProject を依存に張ること。
    // ZenTestPCH.h は gtest とセットでしか使わないので、この分離で困ることはない。
    [Sharpmake.Export]
    public class TestingProject : CommonProject
    {
        public TestingProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Testing";
        }

        // 役割(Docs/Design/Plugins.md §4)。テスト共有 PCH。
        public override ModuleRole Role => ModuleRole.Test;

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Tests";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");
        }
    }
}
