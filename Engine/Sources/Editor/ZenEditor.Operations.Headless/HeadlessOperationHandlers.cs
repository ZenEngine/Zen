using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// Target=Headless の operation のハンドラ登録(契約は ZenEditor.Operations.Contracts、実装はこのライブラリ)。
    /// **zen.exe とエディタの両方がこれを呼ぶ** = 1 操作 1 本(Docs/Design/Operations.md §3.1)。違いは <see cref="IAssetEditHost"/> の実装だけ
    /// (呼び出し側が登録する: zen.exe = <see cref="HeadlessAssetEditHost"/>、エディタ = 開いている実体へ当てる実装)。
    /// 自分を子プロセスで起動する計測・ランタイムやエディタの起動など、プロセスに縛られる op のハンドラは zen.exe 側に残す。
    /// </summary>
    public static class HeadlessOperationHandlers
    {
        public static IServiceCollection AddHeadlessOperationHandlers(this IServiceCollection services)
        {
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
            // データ資産の値(ScriptData。GameVerificationLoop.md §8)。
            services.AddOperationHandler<AssetsDescribeRequest, AssetsDescribeResponse, AssetsDescribeHandler>();
            services.AddOperationHandler<AssetsGetRequest, AssetsGetResponse, AssetsGetHandler>();
            services.AddOperationHandler<AssetsSetRequest, AssetsSetResponse, AssetsSetHandler>();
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
