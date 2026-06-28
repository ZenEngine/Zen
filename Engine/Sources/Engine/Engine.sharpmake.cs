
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

            // Viewport/IViewportClient が RenderGraph/RenderView(RenderCore)と Rhi 型を使う(公開ヘッダに出る)。
            conf.AddPublicDependency<RenderCoreProject>(target);
            // ViewportClientList が IWindowEventListener(AppCore)を公開ヘッダで継承する。
            conf.AddPublicDependency<AppCoreProject>(target);
            // StaticMeshAsset が StaticMeshRenderResource(Renderer)を所有=公開ヘッダに出る。
            conf.AddPublicDependency<RendererProject>(target);
            // StaticMeshAsset::Load が RenderMeshData/ReadMeshAssetFile(MeshCook)・AssetFileHeader(Asset)を .cpp で使う。
            conf.AddPrivateDependency<MeshCookProject>(target);
            // TextureAsset::Load が cooked テクスチャ(TextureCook)を .cpp で読む。
            conf.AddPrivateDependency<TextureCookProject>(target);
            conf.AddPrivateDependency<AssetProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
        }
    }
}
