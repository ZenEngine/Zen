using Sharpmake;

namespace Zen
{
    // Renderer の単体テスト(GoogleTest)。まずはシャドウのカスケードフィット(純関数)を検証する。
    [Sharpmake.Generate]
    public class RendererTestsProject : CommonProject
    {
        public RendererTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "RendererTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            EnableSharedTestPch(conf);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            // ShadowCascadeFit は Renderer の Private ヘッダ。FitCascades は ZNRENDERER_API でエクスポート済み。
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/../Renderer/Private");

            conf.AddPrivateDependency<RendererProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<MeshCookProject>(target);
            conf.AddPrivateDependency<MeshoptimizerProject>(target); // 簡約器の比較テスト(MeshletCookedAssetAudit)が meshopt_simplify を直接呼ぶ
            conf.AddPrivateDependency<PlacementCookProject>(target); // PlacementViabilityGpuTest(GPU 命令列評価の CPU 参照)
            conf.AddPrivateDependency<TerrainCookProject>(target); // 地形編集 GPU テストの CPU 参照(EditLayerCompose/TerrainBuild/WorldDataBuild) // MeshletCookTest(meshlet/LOD 生成の CPU 検証)
            conf.AddPrivateDependency<MeshProject>(target);     // SkinnedMeshCookTest(MeshDescriptor からの溶接検証)
            conf.AddPrivateDependency<AssetProject>(target);    // ConvexHullGenTest(source .znasset の仮組み)
            conf.AddPrivateDependency<JsonProject>(target);     // GpuMemoryDumpTest(ダンプの JSON を読み返す)
            conf.AddPrivateDependency<OffsetAllocatorProject>(target); // TextureStreamerTest(タイルヒープの大きさとビンの切り上げ)
            conf.AddPrivateDependency<TextureCookProject>(target); // MeshletProxyMetric(Masked の抜きのテクスチャ product を読む)
            conf.AddPrivateDependency<EngineProject>(target);      // MeshletProxyMetric(マテリアル product を読む)
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.AddPrivateDependency<TestingProject>(target); // ZenTestPCH.h
            // Slang CPU(host-callable)ターゲットで純シェーダ関数を CPU 実行して検証する
            // (VisBufferRasterMathCpuTest)。include + slang.lib + slang*.dll/slang-llvm.dll を持ち込む。
            conf.AddPrivateDependency<SlangProject>(target);
            // 雲の画質 A/B(CloudImageAbTest)が参照画像を PNG で書き出す。
            conf.AddPrivateDependency<StbProject>(target);

            // 各 .cpp が独立(匿名名前空間のヘルパー)のため Unity ビルドを無効化する。
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
