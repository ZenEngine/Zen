using Sharpmake;

namespace Zen
{
    // FBX → MeshDescriptor → .znasset 変換ツール(ホスト exe)。
    // FBX SDK 依存はここだけに隔離する(ZnMesh 本体は FBX 非依存)。
    [Sharpmake.Generate]
    public class Fbx2AssetProject : CommonProject
    {
        public Fbx2AssetProject()
        {
            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "Fbx2Asset";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Exe;
            UseHostToolsTargetPath(conf); // binaries/tools へ出力(他ホストツールと同じ)

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");

            conf.AddPrivateDependency<MeshProject>(target);
            conf.AddPrivateDependency<MeshCookProject>(target); // MeshDescriptor→RenderMesh + .znasset 書き出し
            conf.AddPrivateDependency<FbxSdkProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);

            // FBX 変換は重い。Debug でも本ツール自身のコード(FBX走査/溶接)は速度最適化する。
            // CRT(/MTd)・イテレータデバッグ(IDL=2)は変えないので Debug のエンジン DLL/Lib とリンク互換。
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Optimization.MaximizeSpeed);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Inline.AnySuitable);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Intrinsic.Enable);
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);
            conf.Options.Add(Options.Vc.Linker.SubSystem.Console);
        }
    }
}
