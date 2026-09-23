using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class ScriptingTestsProject : CommonProject
    {
        public ScriptingTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "ScriptingTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            EnableSharedTestPch(conf);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<ScriptingProject>(target);
            conf.AddPrivateDependency<EngineProject>(target);
            // ScriptSpawnPrefabTest が cooked prefab('ZPFB')を BinaryWriter/SaveTagged で書く。
            conf.AddPrivateDependency<FileSystemProject>(target);
            // ScriptAnimEventTest が SkeletonData/AnimClipData(マーカー付き)を構築する。
            conf.AddPrivateDependency<MeshCookProject>(target);
            // ScriptCharacterPhysicsTest が WorldPhysicsAttachment(CharacterVirtual)を駆動する。
            conf.AddPrivateDependency<PhysicsIntegrationProject>(target);
            // ScriptSchemaHierarchyTest がスクリプト型 schema(JSON)を読む。
            conf.AddPrivateDependency<JsonProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.AddPrivateDependency<TestingProject>(target); // ZenTestPCH.h
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
