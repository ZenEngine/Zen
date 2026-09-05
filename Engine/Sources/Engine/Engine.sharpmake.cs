using System.IO;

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

        // Viewport(ZNENGINE_API)等の公開シンボルを持つので DLL 化(Debug)。Profile/Retail は Lib(モノリシック)。
        protected override string ModuleApiName => "ENGINE";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            // Output は base が ModuleApiName+Debug で DLL、Profile/Retail で Lib に決める(ここでは上書きしない)。

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            EnableSharedPch(conf);

            // Viewport/IViewportClient が RenderGraph/RenderView(RenderCore)と Rhi 型を使う(公開ヘッダに出る)。
            conf.AddPublicDependency<RenderCoreProject>(target);
            // ViewportClientList が IWindowEventListener(AppCore)を公開ヘッダで継承する。
            conf.AddPublicDependency<AppCoreProject>(target);
            // Renderer へは依存しない(Res* は純 CPU データ。Guid→GPU 実体は RenderIntegration の
            // ブリッジキャッシュが持つ)。Engine はヘッドレス(cook ツール/サーバ)で再利用できる。
            // StaticMeshAsset::Load が RenderMeshData/ReadMeshAssetFile(MeshCook)・AssetFileHeader(Asset)を .cpp で使う。
            conf.AddPrivateDependency<MeshCookProject>(target);
            // TextureAsset::Load が cooked テクスチャ(TextureCook)を .cpp で読む。
            conf.AddPrivateDependency<TextureCookProject>(target);
            // ResTerrain.h(公開ヘッダ)が cooked 地形(TerrainCook)の product 宣言を view として公開する。
            conf.AddPublicDependency<TerrainCookProject>(target);
            // Asset は Public(Res*.h 公開ヘッダが ZnAsset/AssetTypeIds.h=wire 型 ID の単一真実を include する)。
            conf.AddPublicDependency<AssetProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);

            // ZenHeaderTool: ZNCLASS/ZNPROPERTY 等のマーカーから <Module>.generated.cpp を再生成する。
            // ZenTools.sln(または GenerateProjectFiles)がビルド済みの Zen-HeaderTool.exe を直接呼ぶ(dotnet run はしない)。
            // ビルド前に走らせてヘッダのマーカー編集に追従(出力不変ならツールが書き換えないので無駄な再コンパイルは無い)。
            // 新規 .generated.cpp(あるモジュールで初の reflect 型)は GenerateProjectFiles の事前実行で拾われる。
            string headerToolExe = Path.Combine(HostToolsTargetPath, "win64", "Zen-HeaderTool.exe");
            string sourcesRoot = Path.Combine(Globals.RootDirectory, "Sources");
            conf.EventPreBuild.Add("\"" + headerToolExe + "\" \"" + sourcesRoot + "\"");
        }
    }
}
