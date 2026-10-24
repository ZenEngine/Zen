using Sharpmake;

namespace Zen
{
    // FBX(ufbx)→ MeshDescriptor → geometry artifact(ZMGI)/skeleton・clip artifact/scene.json を
    // C ABI で公開する importer DLL(binaries/tools/Zen-Fbx2AssetHost.dll)。
    // エディタ(C#)が FbxMeshImporter.cs から P/Invoke する(exe 起動より速く、複数ファイルを並列に変換できる)。
    // CLI の Zen-Fbx2Asset.exe(Tools/Fbx2Asset)は本 DLL の薄いラッパ。ufbx 依存はここだけに隔離する。
    [Sharpmake.Generate]
    public class Fbx2AssetHostProject : CommonProject
    {
        public Fbx2AssetHostProject()
        {
            AddTargets(CommonTarget.GetWin64CookToolTargets()); // Debug + Profile(エディタの既定は Profile)
            Name = "Fbx2AssetHost";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Dll; // binaries/tools/Zen-Fbx2AssetHost.dll
            UseCookToolsTargetPath(conf, target);

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]\Private");
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]\Public");
            conf.ExportDefines.Add("ZEN_FBX2ASSETHOST_DLL"); // 消費側は dllimport 宣言(Public/Fbx2AssetHost.h)
            conf.Defines.Add("ZEN_FBX2ASSETHOST_EXPORTS");

            conf.AddPrivateDependency<MeshProject>(target);
            conf.AddPrivateDependency<MeshCookProject>(target); // MeshDescriptor→RenderMesh + artifact 書き出し
            conf.AddPrivateDependency<UfbxProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);

            // FBX 変換は重い。Debug でも本 DLL 自身のコード(走査/溶接)は速度最適化する。
            // CRT(/MTd)・イテレータデバッグ(IDL=2)は変えないので Debug のエンジン DLL/Lib とリンク互換。
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Optimization.MaximizeSpeed);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Inline.AnySuitable);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Intrinsic.Enable);
        }
    }
}
