using Sharpmake;

[module: Sharpmake.DebugProjectName("Sharpmake.Zen")]

namespace Zen
{
    [Sharpmake.Generate]
    public class ZenSolution : Sharpmake.Solution
    {
        public ZenSolution()
            : base(typeof(CommonTarget))
        {
            IsFileNameToLower = false;

            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Zen";
        }

        [ConfigurePriority(ConfigurePriorities.All)]
        [Configure()]
        public virtual void ConfigureAll(Configuration conf, CommonTarget target)
        {
            conf.SolutionFileName = $"[solution.Name]_[target.Platform]_{target.GraphicAPI}";
            conf.SolutionPath = @"[solution.SharpmakeCsPath]";

            conf.AddProject<EntryProject>(target);
            conf.AddProject<ProjectProject>(target);
            conf.AddProject<InputProject>(target);
            conf.AddProject<DevelopmentProject>(target);
            if (target.Platform == Platform.win64)
            {
                conf.AddProject<ShaderAssetsProject>(target);

                // cook/import ツール群(Debug = Binaries/tools、Profile = Binaries/tools/profile へ配備)。メイン sln に
                // 含めることで「エンジンのフォーマット変更 → ツール配備漏れ → cook 失敗でアセット非表示」の
                // 事故を根治する(AssetSystemV2 N5 で実際に発生した罠)。各構成のフルビルド=その構成のツールが常に最新。
                // エディタの既定は Profile のツール(CommonTarget.GetWin64CookToolTargets)。
                if (target.Optimization == Optimization.Debug || target.Optimization == Optimization.Profile)
                {
                    conf.AddProject<Fbx2AssetHostProject>(target);
                    conf.AddProject<Fbx2AssetProject>(target);
                    conf.AddProject<Gltf2AssetProject>(target);
                    conf.AddProject<TextureCookHostProject>(target);
                    conf.AddProject<TextureCookerProject>(target);
                    conf.AddProject<TerrainCookHostProject>(target);
                    conf.AddProject<TerrainCookerProject>(target);
                    conf.AddProject<PlacementBakeHostProject>(target);
                    conf.AddProject<MeshCookHostProject>(target);
                    conf.AddProject<PrefabCookHostProject>(target);
                    conf.AddProject<UiLayoutCookHostProject>(target);
                }
            }
            conf.AddProject<AssetTestsProject>(target);
            conf.AddProject<TerrainCookTestsProject>(target);
            conf.AddProject<PlacementCookTestsProject>(target);
            conf.AddProject<GroomCookTestsProject>(target);
            conf.AddProject<GroomAlembicTestsProject>(target);
            conf.AddProject<CoreTestsProject>(target);
            conf.AddProject<EngineTestsProject>(target);
            conf.AddProject<ImageTestsProject>(target);
            conf.AddProject<InputTestsProject>(target);
            conf.AddProject<IoTestsProject>(target);
            conf.AddProject<JsonTestsProject>(target);
            conf.AddProject<NavigationTestsProject>(target);
            conf.AddProject<WorldPartitionTestsProject>(target);
            conf.AddProject<NetTestsProject>(target);
            conf.AddProject<PhysicsTestsProject>(target);
            conf.AddProject<RenderCoreTestsProject>(target);
            conf.AddProject<RendererTestsProject>(target);
            conf.AddProject<RenderIntegrationTestsProject>(target);
            conf.AddProject<EditorRuntimeTestsProject>(target);
            conf.AddProject<RhiTestsProject>(target);
            conf.AddProject<ScriptingTestsProject>(target);
            conf.AddProject<ShadingTestsProject>(target);
            conf.AddProject<UiCoreTestsProject>(target);

            // 有効なプラグインのモジュール(解決結果 = .zplugin + プロジェクトの選択。Docs/Design/Plugins.md §3)。
            PluginCatalog.AddToSolution(conf, target);
        }
    }
}
