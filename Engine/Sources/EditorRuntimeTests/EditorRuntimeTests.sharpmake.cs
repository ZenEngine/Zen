using Sharpmake;

namespace Zen
{
    // EditorRuntime(エディタ接続時のランタイム側)の単体テスト(GoogleTest)。GPU もエディタも要らない範囲だけを置く:
    // エディタ同期の受信側(SceneSyncWorldApplier)= メッセージ → World への適用。
    [Sharpmake.Generate]
    public class EditorRuntimeTestsProject : CommonProject
    {
        public EditorRuntimeTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "EditorRuntimeTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            EnableSharedTestPch(conf);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            // 受信側(SceneSyncWorldApplier)はモジュールの内部ヘッダ。公開 API にはせず、テストだけが Private を覗く。
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/../EditorRuntime/Private");

            conf.AddPrivateDependency<EditorRuntimeProject>(target); // public に Engine を連れてくる
            conf.AddPrivateDependency<AssetProject>(target);         // テスト用の ZTFS document を組む
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.AddPrivateDependency<TestingProject>(target); // ZenTestPCH.h

            // 各 .cpp が独立(匿名名前空間のヘルパー)のため Unity ビルドを無効化する。
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
