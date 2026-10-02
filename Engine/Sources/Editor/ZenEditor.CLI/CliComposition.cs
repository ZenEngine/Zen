using System.Collections.Generic;
using System.Reflection;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.CLI.Handlers;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.CLI
{
    /// <summary>
    /// ヘッドレス CLI の DI 合成(UI 非依存)。エディタ App の <c>ServiceConfig</c> に相当するヘッドレス版:
    /// データ層 + コンテンツドメイン(型登録/cooker)+ project-scoped プラグイン + マウント表を組み、
    /// 拡張貢献(<see cref="IModuleContribution.Contribute"/>)を composition root で一度だけ回す。
    ///
    /// <para>
    /// **ドメインは自己登録**: <c>[Module(ModuleKind.Runtime)]</c> を <see cref="ModuleDiscovery"/> で走査する
    /// (編集者と同じ自己登録・中央リスト無)。CLI の出力に UI モジュール DLL は無いので Runtime だけが載る。
    /// AOT の <c>zen-cook</c>(未実装)は反射走査せず source-gen 側で同 kind を集める想定(コマンドと同じ道)。
    /// </para>
    /// </summary>
    internal static class CliComposition
    {
        public static ServiceProvider Build(
            IReadOnlyList<PathPair> roots, IReadOnlyList<IModule> pluginModules)
        {
            var services = new ServiceCollection();

            // データ層(cook/import と共有する単一の真実)。
            ModuleManager.RegisterAll(services, DataModules.Create());
            // コンテンツドメイン(Material/Texture/Mesh/UiLayout 等)を [Module(Runtime)] 走査で自己登録。
            ModuleManager.RegisterAll(services, ModuleDiscovery.Discover(ModuleKind.Runtime));
            // 有効なプラグインの IModule(解決結果に従って読んだもの。Program → PluginLoading)。
            ModuleManager.RegisterAll(services, pluginModules);

            services.AddSingleton<IContentMount>(new ContentMount(roots));

            // リフレクションスキーマ(ランタイムの SchemaDump 出力)。Prefab/Level の cook はコンポーネントの型情報で
            // マージするので要る。無ければ登録しない = EntityFactory を要する cooker は「未登録」として扱われる
            // (App と同じファイル・同じローダ。生成コマンドはエラー文に含める)。
            if (System.IO.File.Exists(EditorPaths.ReflectionSchemaFile))
            {
                services.AddSingleton<ZenEditor.Reflection.TypeRegistry>(_ =>
                    ZenEditor.Reflection.Schema.ReflectionSchemaLoader.LoadFromFileWithOverlay(
                        EditorPaths.ReflectionSchemaFile, EditorPaths.ScriptSchemaFile));
                services.AddSingleton<ZenEditor.Reflection.Entities.EntityFactory>();
            }

            // headless operation のハンドラ(契約は ZenEditor.Operations.Contracts、実装はここ)。
            services.AddOperationHandler<CookRequest, CookResponse, CookHandler>();
            services.AddOperationHandler<RuntimeRunRequest, RuntimeRunResponse, RuntimeRunHandler>(); // エディタ無しの起動→撮影→終了
            services.AddOperationHandler<ReimportSceneRequest, ReimportSceneResponse, ReimportSceneHandler>();
            services.AddOperationHandler<ResaveAssetsRequest, ResaveAssetsResponse, ResaveAssetsHandler>();
            services.AddOperationHandler<CasGcRequest, CasGcResponse, CasGcHandler>();
            services.AddOperationHandler<MigrateAnimationSourcesRequest, MigrateAnimationSourcesResponse, MigrateAnimationSourcesHandler>();
            services.AddOperationHandler<MigrateInputRequest, MigrateInputResponse, MigrateInputHandler>();
            services.AddOperationHandler<TerrainImportHeightmapRequest, TerrainImportHeightmapResponse, TerrainImportHeightmapHandler>();
            services.AddOperationHandler<TerrainAttributesRequest, TerrainAttributesResponse, TerrainAttributesHandler>(); // 地形 op 群(ProceduralLandscape.md §13.12)
            services.AddOperationHandler<TerrainBiomesRequest, TerrainBiomesResponse, TerrainBiomesHandler>(); // バイオーム表(§5.1)
            services.AddOperationHandler<TerrainPaintRequest, TerrainPaintResponse, TerrainPaintHandler>();
            services.AddOperationHandler<TerrainLayersRequest, TerrainLayersResponse, TerrainLayersHandler>();
            services.AddOperationHandler<TerrainFieldRowsRequest, TerrainFieldRowsResponse, TerrainFieldRowsHandler>();
            services.AddOperationHandler<TerrainSampleRequest, TerrainSampleResponse, TerrainSampleHandler>();
            services.AddOperationHandler<EffectCompileRequest, EffectCompileResponse, EffectCompileHandler>();
            services.AddOperationHandler<EffectPresetRequest, EffectPresetResponse, EffectPresetHandler>();
            services.AddOperationHandler<EffectSimulateRequest, EffectSimulateResponse, EffectSimulateHandler>();
            services.AddOperationHandler<EffectDumpRequest, EffectDumpResponse, EffectDumpHandler>();
            services.AddOperationHandler<EffectApplyRequest, EffectApplyResponse, EffectApplyHandler>();
            services.AddOperationHandler<BakePlacementRequest, BakePlacementResponse, BakePlacementHandler>();
            services.AddOperationHandler<PlacementOverrideRequest, PlacementOverrideResponse, PlacementOverrideHandler>();
            services.AddOperationHandler<PlacementHeatmapRequest, PlacementHeatmapResponse, PlacementHeatmapHandler>();
            services.AddOperationHandler<AssetsCreateRequest, AssetsCreateResponse, AssetsCreateHandler>();
            services.AddOperationHandler<AssetsImportRequest, AssetsImportResponse, AssetsImportHandler>();
            services.AddOperationHandler<LevelImportSceneRequest, LevelImportSceneResponse, LevelImportSceneHandler>(); // glTF Feature Tests のステージ(GltfFeatureTests.md §4)
            // データ資産の値(ScriptData。GameVerificationLoop.md §8)。set はエディタが生きていれば委譲される(Program.Dispatch)。
            services.AddOperationHandler<AssetsDescribeRequest, AssetsDescribeResponse, AssetsDescribeHandler>();
            services.AddOperationHandler<AssetsGetRequest, AssetsGetResponse, AssetsGetHandler>();
            services.AddOperationHandler<AssetsSetRequest, AssetsSetResponse, AssetsSetHandler>();
            services.AddOperationHandler<EditorStartRequest, EditorStartResponse, EditorStartHandler>();
            // 性能計測(レベルを開く cold/warm の内訳。EditorPerfMeasurement.md §3)。
            services.AddOperationHandler<BenchLevelOpenRequest, BenchLevelOpenResponse, BenchLevelOpenHandler>();
            // cook の出力が Debug / Profile のネイティブ構成で一致するか(cook キャッシュを構成間で共有する前提の検査)。
            services.AddOperationHandler<BenchCookDeterminismRequest, BenchCookDeterminismResponse, BenchCookDeterminismHandler>();
            // マテリアルの組み立て/インスタンス/メッシュ slot の割り当て(取り込んだシーンのマテリアル組み替え)。
            services.AddTransient<MaterialOperationFiles>();
            services.AddOperationHandler<MaterialCreateRequest, MaterialCreateResponse, MaterialCreateHandler>();
            services.AddOperationHandler<MaterialInstanceRequest, MaterialInstanceResponse, MaterialInstanceHandler>();
            services.AddOperationHandler<MeshSetMaterialsRequest, MeshSetMaterialsResponse, MeshSetMaterialsHandler>();
            services.AddOperationHandler<TextureSetRequest, TextureSetResponse, TextureSetHandler>();

            var provider = services.BuildServiceProvider();

            // 拡張ポイントへの貢献(型登録等)。エディタ App と同じ contract(root で一度だけ列挙)。
            foreach (IModuleContribution contribution in provider.GetServices<IModuleContribution>())
            {
                contribution.Contribute();
            }

            return provider;
        }
    }
}
