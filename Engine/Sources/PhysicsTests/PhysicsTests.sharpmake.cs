
namespace Zen
{
    // Physics(Jolt ラッパ)の単体テスト。GPU 不要・ヘッドレスで剛体シミュレーションの
    // 決定論・静止・レイキャストを検証する。
    [Sharpmake.Generate]
    public class PhysicsTestsProject : CommonProject
    {
        public PhysicsTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "PhysicsTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<PhysicsProject>(target);
            conf.AddPrivateDependency<PhysicsIntegrationProject>(target); // World⇄剛体結線の統合テスト
            conf.AddPrivateDependency<CameraProject>(target);             // SpringArm(衝突 probe が物理を使う)
            conf.AddPrivateDependency<EngineProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.AddPrivateDependency<TestingProject>(target); // ZenTesting/TempDirectory.h
            // メッシュ内包コリジョンのテスト: cooked メッシュ資産の生成(MeshCook)と封筒読み(Asset)。
            conf.AddPrivateDependency<MeshCookProject>(target);
            conf.AddPrivateDependency<AssetProject>(target);
            // 地形の読み直しで当たりを結線し直すテスト: 地形 product の生成(TerrainCook の純関数 + WriteTerrainProduct)。
            conf.AddPrivateDependency<TerrainCookProject>(target);
            // 焼き込み配置のセクタ差分反映テスト: 配置 product の生成(WritePlacementProduct)。
            conf.AddPrivateDependency<PlacementCookProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
