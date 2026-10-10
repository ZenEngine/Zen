
using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class EntryProject : CommonProject
    {
        public EntryProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Entry";
        }

        // 合成ルート: 採用したプラグインや Editor / Cook のモジュールを知ってよい。
        public override ModuleRole Role => ModuleRole.App;

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Exe;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPrivateDependency<AppCoreProject>(target);
            conf.AddPrivateDependency<EngineProject>(target);
            // EngineLoop が RenderSystem/RenderScene(Renderer)を生成する。
            conf.AddPrivateDependency<RendererProject>(target);
            // EngineLoop が RenderSceneBinder(World⇄RenderScene の結線)を生成・注入する(合成ルート)。
            conf.AddPrivateDependency<RenderIntegrationProject>(target);
            conf.AddPrivateDependency<PhysicsIntegrationProject>(target);
            conf.AddPrivateDependency<NavigationIntegrationProject>(target); // World ごとのナビメッシュ(Docs/Design/Navigation.md)
            conf.AddPrivateDependency<WorldPartitionProject>(target); // セルのストリーミング(Docs/Design/WorldPartition.md)
            conf.AddPrivateDependency<ImGuiProject>(target); // デバッグ表示(wp.Debug.Map)
            // カメラのゲームプレイ側(SpringArm)。合成ルートが WorldSpringArmAttachment を per-world に登録する。
            conf.AddPrivateDependency<CameraProject>(target);
            // 合成ルートが dev content として mesh 資産をロードする(ReadMeshAssetFile / RenderMeshData)。
            conf.AddPrivateDependency<MeshCookProject>(target);
            // SceneSync の AttachComponent payload(ZTFS v2)を ParseFieldTagged で読む。
            conf.AddPrivateDependency<AssetProject>(target);
            // 合成ルートが EditorViewportClient(具象)を生成する。EngineLoop は IViewportClient 基底のみ依存。
            conf.AddPrivateDependency<EditorRuntimeProject>(target);
            // 合成ルートが C# スクリプティングホスト(CoreCLR)を生成・World へ sink を添付する。
            conf.AddPrivateDependency<ScriptingProject>(target);
            conf.AddPrivateDependency<UiProject>(target);
            // アクション入力ハブ(InputSystem)+パッドデバイスの所有・毎フレームポーリング(1 箇所)。
            conf.AddPrivateDependency<InputProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            // 検証ループの operation(game.reset / step)の params JSON を読む(GameControlOperations)。
            conf.AddPrivateDependency<JsonProject>(target);
            // dev コマンドレット(--run=SchemaDump 等)。reflection 経由でのみ参照されるため whole-archive で
            // 登録 TU の生存を保証する(下の ConfigureWin64 を参照)。Development は常に Lib。
            conf.AddPrivateDependency<DevelopmentProject>(target);
            // Project: Debug は DLL(Launcher が LoadModule で読む。import lib はシンボル参照が無いのでロード時依存にならない)、
            // Profile/Retail は静的リンク(静的 registrar をアンカーで残す)。プラグインの Game モジュールと同じ扱い。
            conf.AddPrivateDependency<ProjectProject>(target);
            // 有効なプラグインの Game モジュール(解決結果が真実)。Launcher は生成ヘッダの一覧を LoadModule する。
            PluginCatalog.LinkEnabledGameModules(conf, target);

            // Tracy クライアント実体は Core.dll に同居・export 済み([[cpu-profiling]])。
            // 計装側が参照する tracy::* は Core 経由(TRACY_IMPORTS + Core.dll)で解決されるため、
            // Entry が個別に Tracy をリンクする必要はない。
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);
            conf.Options.Add(Options.Vc.Linker.SubSystem.Windows);

            // 静的自己登録(CVar/ConsoleCommand/TypeRegistry)の whole-archive はここでは書かない:
            // CommonProject.PostLink() が「EXE がリンクするファーストパーティ static lib は常に whole-archive」
            // を全 EXE(テスト含む)へ一律適用する(手書きリストの二重管理は廃止)。
        }
    }
}
