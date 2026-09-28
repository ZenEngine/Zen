using Sharpmake;

namespace Zen
{
    // XeSS プラグインのテスト(GoogleTest)。SDK 配布・Recipe への介入・実パイプラインでの超解像を検証する。
    [Sharpmake.Generate]
    public class XeSSTestsProject : CommonProject
    {
        public XeSSTestsProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "XeSSTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            EnableSharedTestPch(conf);

            conf.SolutionFolder = "Plugins/XeSS";
            conf.Output = Configuration.OutputType.Exe;

            // PerView 定数のミラー(Passes/DeferredLighting.PsDeferredLighting.g.h)。
            AddGeneratedShaderHeaders(conf, target);

            conf.AddPrivateDependency<XessUpscalerProject>(target);
            conf.AddPrivateDependency<RendererProject>(target);
            // Renderer の公開ヘッダが MeshCook / TerrainCook のヘッダを include するが、Renderer はそれらを private 依存に
            // しているので使う側が補う(RendererTests と同じ。Plugins.md §7 の「実行時 → cook 依存」を解けば不要になる)。
            conf.AddPrivateDependency<MeshCookProject>(target);
            conf.AddPrivateDependency<TerrainCookProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.AddPrivateDependency<TestingProject>(target); // ZenTestPCH.h

            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
