using System.IO;

namespace Zen
{
    // カメラのゲームプレイ側パッケージ(Docs/Design/CameraModel.md §12-1 の "ZnCamera" の置き場)。
    // 本体(CameraDirector / WorldCameraAttachment)は Engine にあり、ここは「出力用カメラ Entity の Transform を書く」
    // 振る舞い(SpringArm = ブーム + 衝突 probe + ラグ。Docs/Design/SpringArm.md)を持つ。
    // 衝突 probe は PhysicsIntegration(WorldPhysicsAttachment::Physics().CastSphere)へ private 依存。
    [Sharpmake.Generate]
    public class CameraProject : CommonProject
    {
        public CameraProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Camera";
        }

        // 役割(Docs/Design/Plugins.md §4)。World と PhysicsIntegration の上に立つ(SpringArm の衝突)。
        public override ModuleRole Role => ModuleRole.Integration;

        protected override string ModuleApiName => "CAMERA";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            // SpringArmComponent / WorldSpringArmAttachment は Engine の EntityComponent / WorldSubsystem を公開ヘッダに出す。
            conf.AddPublicDependency<EngineProject>(target);
            // 衝突 probe(球スイープ)は .cpp だけ。
            conf.AddPrivateDependency<PhysicsIntegrationProject>(target);
            conf.AddPrivateDependency<PhysicsProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);

            // ZenHeaderTool: ZNCLASS/ZNPROPERTY(SpringArmComponent)から Camera.generated.cpp を再生成する(Engine と同じ)。
            string headerToolExe = Path.Combine(HostToolsTargetPath, "win64", "Zen-HeaderTool.exe");
            string sourcesRoot = Path.Combine(Globals.RootDirectory, "Sources");
            conf.EventPreBuild.Add("\"" + headerToolExe + "\" \"" + sourcesRoot + "\"");
        }
    }
}
