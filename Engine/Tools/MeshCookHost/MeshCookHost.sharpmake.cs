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

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            // CoACD は例外を投げるため本ツール DLL は例外有効(ImageExr と同じ「例外 ON を
            // ツール/隔離モジュールに閉じる」方針。ランタイムは無関係)。
            // _HAS_EXCEPTIONS=0 は ConfigureWin64(base)で足されるため、Remove もここで行う
            // (ConfigureAll では後段で再付与されて効かない)。0 のままだと catch が機能せず即 terminate。
            conf.Defines.Remove("_HAS_EXCEPTIONS=0");
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Exceptions.Enable);
        }
    }
}
