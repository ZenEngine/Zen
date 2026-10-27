using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// Target=Headless の operation のハンドラ登録(契約は ZenEditor.Operations.Contracts、実装はこのライブラリ)。
    /// **zen.exe とエディタの両方がこれを呼ぶ** = 1 操作 1 本(Docs/Design/Operations.md §3.1)。アセットを書く入口 <see cref="AssetEditing"/> / レベルの入口 <see cref="LevelEditing"/> も同じ(§6f.3)。
    /// 違いは合成ルートが登録する <see cref="OperationHostName"/> だけ。
    /// 自分を子プロセスで起動する計測・ランタイムやエディタの起動など、プロセスに縛られる op のハンドラは zen.exe 側に残す。
    /// </summary>
    public static class HeadlessOperationHandlers
    {
        public static IServiceCollection AddHeadlessOperationHandlers(this IServiceCollection services)
        {
            // アセットを書く op の保護と後始末(Operations.md §6f.3)。zen.exe とエディタで同じもの(エディタは観測者とストロークの占有が足される)。
            services.AddSingleton<AssetEditLocks>();
            services.AddSingleton<AssetEditGuard>();
            services.AddSingleton<AssetEditCommitter>();
            services.AddSingleton<AssetEditing>(); // OperationHostName は合成ルート(zen.exe / エディタ)が登録する
            services.AddSingleton<LevelEditing>(); // レベルは ISceneService が開いている文書へ当てる(開いていなければ開く)
            services.AddSingleton<AssetReading>(); // 型を問わない読み(レベルは LevelEditing、他は IAssetManager の共有実体)
            services.AddSingleton<AssetWriting>(); // 型を問わない書き(レベルは LevelEditing、他は AssetEditing)
            services.AddOperationHandler<CookRequest, CookResponse, CookHandler>();
            services.AddOperationHandler<ReimportSceneRequest, ReimportSceneResponse, ReimportSceneHandler>();
            services.AddOperationHandler<ResaveAssetsRequest, ResaveAssetsResponse, ResaveAssetsHandler>();
            services.AddOperationHandler<CasGcRequest, CasGcResponse, CasGcHandler>();
            services.AddOperationHandler<MigrateAnimationSourcesRequest, MigrateAnimationSourcesResponse, MigrateAnimationSourcesHandler>();
            services.AddOperationHandler<MigrateInputRequest, MigrateInputResponse, MigrateInputHandler>();
            // 地形 op 群(ProceduralLandscape.md §13.12)。
            services.AddOperationHandler<TerrainImportHeightmapRequest, TerrainImportHeightmapResponse, TerrainImportHeightmapHandler>();
            services.AddOperationHandler<TerrainAttributesRequest, TerrainAttributesResponse, TerrainAttributesHandler>();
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
            // アセットの値(Operations.md §6f.4: describe / get / set は全アセット型 + object)。
            services.AddOperationHandler<AssetsDescribeRequest, AssetsDescribeResponse, AssetsDescribeHandler>();
            services.AddOperationHandler<AssetsGetRequest, AssetsGetResponse, AssetsGetHandler>();
            services.AddOperationHandler<AssetsSetRequest, AssetsSetResponse, AssetsSetHandler>();
            // レベルのコンポーネントの値(SceneEditModel.md §4)。文書は LevelEditing が開く(ISceneService)。
            services.AddOperationHandler<LevelSetRequest, LevelSetResponse, LevelSetHandler>();
            // レベルの構造編集(SceneEditModel.md §5)。組み立てと検証は GUI と共通の EntityEdits。
            services.AddOperationHandler<LevelEntityListRequest, LevelEntityListResponse, LevelEntityListHandler>();
            // World(レベル)の読み(Operations.md §6f.4 段 2)。[asset] 省略 = 開いている World。
            services.AddOperationHandler<WorldListEntitiesRequest, WorldListEntitiesResponse, WorldListEntitiesHandler>();
            services.AddOperationHandler<WorldFindEntityRequest, WorldFindEntityResponse, WorldFindEntityHandler>();
            services.AddOperationHandler<EntityDescribeRequest, EntityDescribeResponse, EntityDescribeHandler>();
            services.AddOperationHandler<LevelEntityCreateRequest, LevelStructureResponse, LevelEntityCreateHandler>();
            services.AddOperationHandler<LevelEntityDeleteRequest, LevelStructureResponse, LevelEntityDeleteHandler>();
            services.AddOperationHandler<LevelEntityReparentRequest, LevelStructureResponse, LevelEntityReparentHandler>();
            services.AddOperationHandler<LevelComponentAddRequest, LevelStructureResponse, LevelComponentAddHandler>();
            services.AddOperationHandler<LevelComponentRemoveRequest, LevelStructureResponse, LevelComponentRemoveHandler>();
            // World / Entity の構造編集(Operations.md §6f.4 段 3-b)。[asset] 省略 = 開いている World、対象は object。Prefab はタブの文書 / 共有実体。
            services.AddOperationHandler<WorldCreateEntityRequest, WorldStructureResponse, WorldCreateEntityHandler>();
            services.AddOperationHandler<EntityDestroyRequest, WorldStructureResponse, EntityDestroyHandler>();
            services.AddOperationHandler<EntitySetParentRequest, WorldStructureResponse, EntitySetParentHandler>();
            services.AddOperationHandler<EntityAddComponentRequest, WorldStructureResponse, EntityAddComponentHandler>();
            services.AddOperationHandler<EntityRemoveComponentRequest, WorldStructureResponse, EntityRemoveComponentHandler>();
            // マテリアルの組み立て/インスタンス/メッシュ slot の割り当て(取り込んだシーンのマテリアル組み替え)。
            services.AddTransient<MaterialOperationFiles>();
            services.AddOperationHandler<MaterialCreateRequest, MaterialCreateResponse, MaterialCreateHandler>();
            services.AddOperationHandler<MaterialInstanceRequest, MaterialInstanceResponse, MaterialInstanceHandler>();
            services.AddOperationHandler<MeshSetMaterialsRequest, MeshSetMaterialsResponse, MeshSetMaterialsHandler>();
            services.AddOperationHandler<TextureSetRequest, TextureSetResponse, TextureSetHandler>();
            return services;
        }
    }
}
