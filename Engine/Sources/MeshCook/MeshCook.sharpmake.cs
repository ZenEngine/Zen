using Sharpmake;

namespace Zen
{
    // ZnMesh(MeshDescriptor)→ 描画用メッシュ(RenderMeshData)への変換 + .znasset 入出力。
    // Fbx2Asset(書き出し)/ cooker DLL / ランタイム(読み込み)が共有する。ZnMesh 本体は純ドメインに保つ。
    [Sharpmake.Generate]
    public class MeshCookProject : CommonProject
    {
        public MeshCookProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "MeshCook";
        }

        // 役割(Docs/Design/Plugins.md §4)。
        public override ModuleRole Role => ModuleRole.Cook;

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<MeshProject>(target);
            conf.AddPublicDependency<AssetProject>(target);   // AssetFile(ZNAS, bulk)
            conf.AddPrivateDependency<FileSystemProject>(target); // Archive(BinaryWriter/Reader)
            conf.AddPrivateDependency<CoreProject>(target);
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            // meshlet 生成と LOD 簡約(BuildMeshlets.cpp)。プレビルド静的 lib(win64 のみ)。
            conf.AddPrivateDependency<MeshoptimizerProject>(target);

            // MikkTSpace 接線生成(RenderMesh.cpp BuildRenderMesh)。プレビルド静的 lib(win64 のみ)。
            conf.AddPrivateDependency<MikkTSpaceProject>(target);

            // METIS(グラフ分割の実験用 opt-in。GraphPartition.cpp。MeshletCookQuality.md §100)。プレビルド静的 lib(win64 のみ)。ZEN_WITH_METIS=1。
            conf.AddPrivateDependency<MetisProject>(target);
        }
    }
}
