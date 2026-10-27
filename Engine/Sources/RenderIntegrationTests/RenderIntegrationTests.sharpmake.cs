using Sharpmake;

namespace Zen
{
    // RenderIntegration(World ⇄ RenderScene の結線層)の単体テスト(GoogleTest)。
    // binder 登録簿の型解決(GPU 不要)と、実デバイス上での結線/可視性漏斗の往復(GPU 必要・無ければ skip)。
    [Sharpmake.Generate]
    public class RenderIntegrationTestsProject : CommonProject
    {
        public RenderIntegrationTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "RenderIntegrationTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            EnableSharedTestPch(conf);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<RenderIntegrationProject>(target); // public に Engine/Renderer を連れてくる
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target); // タグ付き直列化の往復テスト
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.AddPrivateDependency<AssetProject>(target);        // SaveAssetFile(テスト用の cooked を書く)
            conf.AddPrivateDependency<TextureCookProject>(target);  // WriteTextureProduct
            conf.AddPrivateDependency<GroomCookProject>(target);    // GroomBindingTest(手続き生成 → cook → product)
            conf.AddPrivateDependency<MeshCookProject>(target);     // RenderSceneBinderTest(手続き生成のメッシュ → cooked ResStaticMesh)
            conf.AddPrivateDependency<TestingProject>(target); // ZenTestPCH.h

            // 各 .cpp が独立(匿名名前空間のヘルパー)のため Unity ビルドを無効化する。
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
