using Sharpmake;

namespace Zen
{
    // MeshCook(ZnMesh→ランタイムフォーマット変換)を C ABI で公開する cooker DLL。
    // エディタ(C#)が StaticMeshCooker.cs から P/Invoke する。FBX 依存は持たない
    // (FBX→.znasset は Tools/Fbx2Asset.exe の担当。本 DLL は .znasset→cook 済み .znasset)。
    [Sharpmake.Generate]
    public class MeshCookHostProject : CommonProject
    {
        public MeshCookHostProject()
        {
            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "MeshCookHost";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Dll; // binaries/tools/Zen-MeshCookHost.dll
            UseHostToolsTargetPath(conf);

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");

            // MeshCook が公開依存で Mesh/Asset を持ち込む。Core は Guid/Memory のため。
            conf.AddPrivateDependency<MeshCookProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
        }
    }
}
