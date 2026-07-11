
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
            // 合成ルートが dev content として mesh 資産をロードする(ReadMeshAssetFile / RenderMeshData)。
            conf.AddPrivateDependency<MeshCookProject>(target);
            // SceneSync の AttachComponent payload(ZTBS)を ParseTaggedBinary で読む。
            conf.AddPrivateDependency<AssetProject>(target);
            // 合成ルートが EditorViewportClient(具象)を生成する。EngineLoop は IViewportClient 基底のみ依存。
            conf.AddPrivateDependency<EditorRuntimeProject>(target);
            conf.AddPrivateDependency<UiProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            // dev コマンドレット(--run=SchemaDump 等)。reflection 経由でのみ参照されるため whole-archive で
            // 登録 TU の生存を保証する(下の ConfigureWin64 を参照)。Development は常に Lib。
            conf.AddPrivateDependency<DevelopmentProject>(target);
            conf.AddPrivateDependency<ProjectProject>(
                target,
                DependencySetting.OnlyBuildOrder);

            // Tracy クライアント実体は Core.dll に同居・export 済み([[cpu-profiling]])。
            // 計装側が参照する tracy::* は Core 経由(TRACY_IMPORTS + Core.dll)で解決されるため、
            // Entry が個別に Tracy をリンクする必要はない。
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);
            conf.Options.Add(Options.Vc.Linker.SubSystem.Windows);

            // 静的自己登録(CVar/ConsoleCommand/TypeRegistry)を保持するためファーストパーティをwhole-archive。
            if (target.Optimization == Optimization.Debug)
            {
                // 全エンジンモジュールがDebugでDLL化済み → 各DLLがロード時に登録するため whole-archive 対象外。
                // ただし Development は常に Lib(自動ロードされる DLL ではない)なので、Debug でも whole-archive で
                // 自己登録コマンドレットの TU を保持する必要がある。
                AddFirstPartyWholeArchive(conf, "Development");
            }
            else
            {
                // RenderIntegration: WorldRenderAttachment の TypeRegistrar(リフレクション静的登録)を保持する。
                AddFirstPartyWholeArchive(conf, "Core", "AppCore", "Engine", "EditorRuntime", "Ui", "FileSystem", "Rhi", "RenderCore", "RenderIntegration", "Development");
            }
        }
    }
}
