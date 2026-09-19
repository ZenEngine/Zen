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
            // ResStaticMesh.h(公開ヘッダ)が CollisionPolicy(MeshCook)を公開する(Collision.md §3-1: Auto の
            // 解決関数を cook/結線層で共有)。MeshCollisionView.h も RenderMesh.h の product 型を view として公開。
            conf.AddPublicDependency<MeshCookProject>(target);
            // TextureAsset::Load が cooked テクスチャ(TextureCook)を .cpp で読む。
            conf.AddPrivateDependency<TextureCookProject>(target);
            // ResTerrain.h(公開ヘッダ)が cooked 地形(TerrainCook)の product 宣言を view として公開する。
            conf.AddPublicDependency<TerrainCookProject>(target);
            conf.AddPublicDependency<PlacementCookProject>(target); // 焼き込み配置 product(ResPlacedInstances)
            // Asset は Public(Res*.h 公開ヘッダが ZnAsset/AssetTypeNames.h=正典型名を include する)。
            conf.AddPublicDependency<AssetProject>(target);
            // ResInputMappingContext.h(公開ヘッダ)が入力定義(InputSettings)を、WorldInputAttachment が
            // PlayerInputRegistry を公開する(Docs/Design/Input.md)。Input は Engine 非依存=循環なし。
            conf.AddPublicDependency<InputProject>(target);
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
