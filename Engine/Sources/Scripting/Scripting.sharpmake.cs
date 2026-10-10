using Sharpmake;

namespace Zen
{
    // C# スクリプティングホスト。CoreCLR(.NET 10)を in-process で起動し(NetHost=nethost/hostfxr)、
    // managed 側 ZenManaged.dll と関数ポインタ表を交換する。スクリプトの実行単位は ScriptComponent(Engine)。
    [Sharpmake.Generate]
    public class ScriptingProject : CommonProject
    {
        public ScriptingProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Scripting";
        }

        // 役割(Docs/Design/Plugins.md §4)。World・物理と CoreCLR を結ぶ。
        public override ModuleRole Role => ModuleRole.Integration;

        protected override string ModuleApiName => "SCRIPTING";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);
            conf.AddPrivateDependency<EngineProject>(target);
            // Character interop(characterSetVelocity 等)が WorldPhysicsAttachment へ委譲する。
            conf.AddPrivateDependency<PhysicsIntegrationProject>(target);
            conf.AddPrivateDependency<NavigationIntegrationProject>(target); // v39: C# のナビゲーション(Navigation.md N3)
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);
            conf.AddPrivateDependency<NetHostProject>(target);
        }
    }
}
