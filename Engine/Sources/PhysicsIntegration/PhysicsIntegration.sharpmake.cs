
namespace Zen
{
    // Engine(World/Entity)と Physics(Jolt ラッパ)の橋渡し層。RenderIntegration と同形:
    // World の物理アスペクト(WorldPhysicsAttachment)を提供し、component ⇄ 剛体の結線・
    // 固定タイムステップ・transform 書き戻しを担う。結線コード(生成・注入)は EngineLoop 側。
    [Sharpmake.Generate]
    public class PhysicsIntegrationProject : CommonProject
    {
        public PhysicsIntegrationProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "PhysicsIntegration";
        }

        protected override string ModuleApiName => "PHYSICSINTEGRATION";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            // WorldPhysicsAttachment.h が World/EntityId(Engine)と PhysicsWorld(Physics)を公開ヘッダに出す。
            conf.AddPublicDependency<EngineProject>(target);
            conf.AddPublicDependency<PhysicsProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            // メッシュ内包コリジョン: cooked 頂点/インデックス(RenderMeshView)を .cpp で読む。
            conf.AddPrivateDependency<MeshCookProject>(target);
        }
    }
}
