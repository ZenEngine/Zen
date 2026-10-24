using Sharpmake;

namespace Zen
{
    // FBX → geometry artifact / scene.json 変換の CLI(ホスト exe)。実体は Zen-Fbx2AssetHost.dll
    // (Tools/Fbx2AssetHost)で、本 exe は引数解釈とログ出力だけの薄いラッパ。
    // 手動変換・自己テスト(--selftest / --selftest-skin)・スクリプト用途に残す(エディタは DLL を直接呼ぶ)。
    [Sharpmake.Generate]
    public class Fbx2AssetProject : CommonProject
    {
        public Fbx2AssetProject()
        {
            AddTargets(CommonTarget.GetWin64CookToolTargets()); // Debug + Profile(エディタの既定は Profile)
            Name = "Fbx2Asset";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Exe;
            UseCookToolsTargetPath(conf, target); // binaries/tools へ出力(他ホストツールと同じ)

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");

            conf.AddPrivateDependency<Fbx2AssetHostProject>(target); // Public/Fbx2AssetHost.h + import lib
            conf.AddPrivateDependency<CoreProject>(target);          // メモリオーバーライド(全 EXE 必須)
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);
            conf.Options.Add(Options.Vc.Linker.SubSystem.Console);
        }
    }
}
