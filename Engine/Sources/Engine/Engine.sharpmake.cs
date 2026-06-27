
namespace Zen
{
    [Sharpmake.Generate]
    public class EngineProject : CommonProject
    {
        public EngineProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Engine";
        }

        // 注: Engine は現状 public な実体シンボルを持たない空モジュール(Viewport は stub)。
        // export ゼロの DLL は import lib が生成されず消費側が LNK1181 になるため、実APIが付くまで Lib のままにする。
        // 実装が増えて公開シンボルが出たら ModuleApiName => "ENGINE" を有効化して DLL 化する。
        // protected override string ModuleApiName => "ENGINE";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<RendererProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            // CameraController が HAL の入力(IWindowEventListener)を実装する。
            conf.AddPrivateDependency<AppCoreProject>(target);
        }
    }
}
