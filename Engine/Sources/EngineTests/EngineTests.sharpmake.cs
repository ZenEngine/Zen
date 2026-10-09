using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class EngineTestsProject : CommonProject
    {
        public EngineTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "EngineTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            EnableSharedTestPch(conf);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<EngineProject>(target);
            conf.AddPrivateDependency<EditorRuntimeProject>(target);
            conf.AddPrivateDependency<AssetProject>(target); // テストが .znasset を書く(SaveAssetFile)
            conf.AddPrivateDependency<MeshCookProject>(target); // AnimationPoseTest(SkeletonData/AnimClipData の構築)
            conf.AddPrivateDependency<TerrainCookProject>(target); // ResTerrainLoadTest(cook 純関数 + WriteTerrainProduct)
            conf.AddPrivateDependency<TextureCookProject>(target); // MipChainTest(mip チェーン純関数)/ CubemapAxesTest(キューブの cook)
            conf.AddPrivateDependency<ImageProject>(target); // CubemapAxesTest(.hdr のデコード)
            conf.AddPrivateDependency<ProjectProject>(target); // ProjectModuleTest(Debug=DLL / それ以外=静的リンク)
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.AddPrivateDependency<TestingProject>(target); // ZenTestPCH.h
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
