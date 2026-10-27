
namespace Zen
{
    // C++ ランタイム側のエディタ専用モジュール(エディタビューポート操作)。
    // フライ/オービットの EditorViewportClient(IViewportClient 具象)を提供する。
    // ゲーム配布には含めない seam(UE の Editor/Runtime 分離)。
    [Sharpmake.Generate]
    public class EditorRuntimeProject : CommonProject
    {
        public EditorRuntimeProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "EditorRuntime";
        }

        // 役割(Docs/Design/Plugins.md §4)。エディタ連携(ランタイムのプロセスに載るがエディタ専用)。
        public override ModuleRole Role => ModuleRole.Editor;

        // 公開シンボル(EditorViewportClient)を持つので DLL 化(Debug)。Profile/Retail は Lib(モノリシック)。
        protected override string ModuleApiName => "EDITORRUNTIME";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            // IViewportClient / CameraView / RenderView は Engine 公開。入力は AppCore(IWindowEventListener)。
            conf.AddPublicDependency<EngineProject>(target);
            conf.AddPrivateDependency<AppCoreProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            // エディタリンク(EditorLink)の生 TCP は Net モジュール(TcpStream)を使う。
            conf.AddPrivateDependency<NetProject>(target);
            // EditorLinkSubsystem が GPU キャプチャ通知(rhi::SetGpuCaptureNotifier)を直接フックする。
            conf.AddPrivateDependency<RhiProject>(target);
            // SceneSync/Picking サブシステムが RenderSceneBinder(World⇄RenderScene の結線)を使う。
            conf.AddPrivateDependency<RenderIntegrationProject>(target);
            // SceneSync の床スナップ(End)・クリックの当たりが World の物理(WorldPhysicsAttachment のレイ)を使う。
            conf.AddPrivateDependency<PhysicsIntegrationProject>(target);
            // SceneSyncWorldApplier がコンポーネント blob の読みに TaggedBinaryReader を使う。
            conf.AddPrivateDependency<AssetProject>(target);
            // EditorViewportClient のゲームパッドナビ(IGamepadDevice ポーリング)。
            conf.AddPrivateDependency<InputProject>(target);
            // PreviewViewportSession が第 2 OS ウィンドウ(UiWindow/UiApplication の per-window 描画経路)を持つ。
            conf.AddPrivateDependency<UiProject>(target);
            // プレビュー窓の統計オーバーレイを ImGui で描く(UiRenderer::SetWindowImGuiDraw)。
            // ImGui を Ui の外で使う最初の箇所。将来 ImGui をプラグインへ切り出すときは、
            // この依存が「デバッグ UI へ依存しているモジュール」の目印になる。
            conf.AddPrivateDependency<ImGuiProject>(target);
            // viewport.screenshot の PNG エンコード(stb_image_write。実装は Ui モジュール、ここは宣言のみ)。
            conf.AddPrivateDependency<StbProject>(target);
            // MaterialPreviewController がプレビュー球を手続き生成して .znasset 化する(RenderMeshData/WriteMeshAssetFile)。
            conf.AddPrivateDependency<MeshCookProject>(target);
            conf.AddPrivateDependency<TerrainCookProject>(target); // ブラシの重み/マスク(BrushApply.h)を植生ブラシが CPU で使う(§13.13)
        }
    }
}
