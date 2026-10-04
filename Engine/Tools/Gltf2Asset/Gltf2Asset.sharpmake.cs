using Sharpmake;

namespace Zen
{
    // glTF (.gltf/.glb) → MeshDescriptor → geometry artifact + scene.json 変換ツール(ホスト exe)。
    // Fbx2Asset と同じ外部インポータ契約(ディレクトリ出力)。tinygltf 依存はここだけに隔離する。
    [Sharpmake.Generate]
    public class Gltf2AssetProject : CommonProject
    {
        public Gltf2AssetProject()
        {
            AddTargets(CommonTarget.GetWin64CookToolTargets()); // Debug + Profile(エディタの既定は Profile)
            Name = "Gltf2Asset";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Exe;
            UseCookToolsTargetPath(conf, target); // binaries/tools へ出力(他ホストツールと同じ)

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");

            conf.AddPrivateDependency<MeshProject>(target);
            conf.AddPrivateDependency<MeshCookProject>(target); // MeshDescriptor→RenderMesh + geometry blob 書き出し
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<TinyGltfProject>(target);
            conf.AddPrivateDependency<StbProject>(target); // 画像デコード/PNG 書き出し(GLB 埋め込み/jpg → png)

            // 変換は重い。Debug でも本ツール自身のコード(走査/溶接)は速度最適化する。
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
