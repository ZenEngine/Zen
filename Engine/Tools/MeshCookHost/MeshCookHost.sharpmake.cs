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
            AddTargets(CommonTarget.GetWin64CookToolTargets()); // Debug + Profile(エディタの既定は Profile)
            Name = "MeshCookHost";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Dll; // binaries/tools/Zen-MeshCookHost.dll
            UseCookToolsTargetPath(conf, target);

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");

            // MeshCook が公開依存で Mesh/Asset を持ち込む。Core は Guid/Memory のため。
            conf.AddPrivateDependency<MeshCookProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);

            // 凸包生成(ConvexHullGen.cpp)。CoACD = 分解モード、Jolt = SingleHull 即席モード
            // (ランタイムと同じハルビルダー=形状が物理と一致)。どちらもエディタ操作用で cook 経路では呼ばない。
            conf.AddPrivateDependency<CoAcdProject>(target);
            conf.AddPrivateDependency<JoltPhysicsProject>(target);
        }
    }
}
