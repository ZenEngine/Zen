
namespace Zen
{
    [Sharpmake.Generate]
    public class UiProject : CommonProject
    {
        public UiProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Ui";
        }

        // 役割(Docs/Design/Plugins.md §4)。UiCore と Renderer / RenderIntegration を結ぶ。
        public override ModuleRole Role => ModuleRole.Integration;

        // Debug=DLL / 非Debug=モノリシックLib。
        protected override string ModuleApiName => "UI";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            // ゲームUIフレームワーク(ウィジェットツリー/binding/DrawList)。UiSystem.h が公開ヘッダで
            // ZnUiCore 型を返すため public 伝播。
            conf.AddPublicDependency<UiCoreProject>(target);
            conf.AddPrivateDependency<RhiProject>(target);
            conf.AddPrivateDependency<RenderCoreProject>(target);
            // ゲームパッドのフォーカスナビゲーション(UiSystem がポーリングして nav アクション化)。
            conf.AddPrivateDependency<InputProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<AppCoreProject>(target);
            conf.AddPublicDependency<ImGuiProject>(target);
            // コンポーザが Viewport(Engine)を描画→合成する。合成 PSO 用に ShaderLibrary(Renderer)も使う。
            conf.AddPrivateDependency<EngineProject>(target);
            conf.AddPrivateDependency<RendererProject>(target);
            // viewport 1 枚の描画は結線層の RenderViewport(RenderIntegration)を呼ぶ。
            conf.AddPrivateDependency<RenderIntegrationProject>(target);
            // TakeScreenShot: backbuffer readback → PNG 書き出し(stb_image_write)。
            conf.AddPrivateDependency<StbProject>(target);

            // シェーダーコンパイラ生成の .g.h(Composite パス定数ミラー)を使用する。
            AddGeneratedShaderHeaders(conf, target);
        }
    }
}
