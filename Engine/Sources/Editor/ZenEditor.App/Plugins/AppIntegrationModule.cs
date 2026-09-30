using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.Plugins.Contributions;
using ZenEditor.Core.Modules;
using ZenEditor.UI;

namespace ZenEditor.App.Plugins
{
    /// <summary>
    /// ホスト(App)が合成ルートとして所有する貢献(<see cref="IModuleContribution"/>)を登録する。
    ///
    /// ここに残すのは「単一の機能パネルに属さない横断的な統合」だけ:
    ///  - ランタイム⇔エディタの同期グルー(シーン/選択/ギズモ)
    ///  - シェル・ビューポート・アセットエディタ基盤
    ///  - 複数サブシステムを束ねるツール(スクリプト統合/RenderGraph ダンプ/参照ビューア)
    ///
    /// 個々のドッキングパネル(コンテンツブラウザ/アウトライナー/詳細)の配線は、
    /// もはや App ではなくそれぞれの機能モジュール(ContentBrowserModule 等)が自前で所有する。
    /// </summary>
    [Module(ModuleKind.Editor)]
    internal sealed class AppIntegrationModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // --- シェル / 基盤 ---
            services.AddSingleton<IModuleContribution, CoreShellContribution>();
            services.AddSingleton<IModuleContribution, ViewportContribution>();
            services.AddSingleton<IModuleContribution, BuildContribution>(); // Build メニュー(ライティングのベイク)
            services.AddSingleton<IModuleContribution, AssetEditorsContribution>();
            services.AddSingleton<IModuleContribution, MeshPreviewMenuContribution>(); // メッシュプレビューのメニューバー
            services.AddSingleton<IModuleContribution, TextureEditorMenuContribution>(); // テクスチャエディタのメニューバー
            services.AddSingleton<IModuleContribution, ThumbnailGenerationContribution>(); // ランタイム描画サムネ生成
            services.AddSingleton<IModuleContribution, ProfilingContribution>();          // Tools ▸ Open Tracy Profiler

            // --- ランタイム⇔エディタ 同期グルー(単一機能に属さない) ---
            services.AddSingleton<IModuleContribution, SceneSyncContribution>();
            services.AddSingleton<IModuleContribution, SelectionSyncContribution>();      // 選択⇔ランタイム(ピック/アウトライン)
            services.AddSingleton<IModuleContribution, SceneDeleteContribution>();       // モデル選択のグローバル Delete
            services.AddSingleton<IModuleContribution, SceneDuplicateContribution>();    // モデル選択の複製(Ctrl+D。参照の付け替えつき)
            services.AddSingleton<IModuleContribution, SceneClipboardContribution>();    // モデル選択のコピー/貼り付け(Ctrl+C/V。Prefab の配置は配置ごと)
            services.AddSingleton<IModuleContribution, GizmoTransformSyncContribution>(); // ギズモ書き戻し(ランタイム → エディタ)
            services.AddSingleton<IModuleContribution, ComponentFieldsSyncContribution>(); // ビューポートでのコンポーネント編集の書き戻し(ランタイム → エディタ・型を問わない)
            services.AddSingleton<IModuleContribution, TerrainEditContribution>();       // 地形ブラシの差分書き戻し(ランタイム → TerrainAsset)+ Undo
            services.AddSingleton<IModuleContribution, TerrainLayerCommandsContribution>(); // Terrain パネルのレイヤー行: 右クリック / F2 / Delete
            services.AddSingleton<TerrainSplineSyncContribution>();                          // terrain.spline op(App/Operations)も同じ実体を使う
            services.AddSingleton<IModuleContribution>(sp => sp.GetRequiredService<TerrainSplineSyncContribution>()); // レベルの TerrainSplineComponent → TerrainAsset.Splines(道・川。セクタ差分 / ライブ cook)
            services.AddSingleton<TerrainPatchSyncContribution>();                           // terrain.volume op も同じ実体
            services.AddSingleton<IModuleContribution>(sp => sp.GetRequiredService<TerrainPatchSyncContribution>()); // レベルの TerrainPatchComponent(地形ボリューム)→ TerrainAsset.Patches(§13.15)
            services.AddSingleton<IModuleContribution, TerrainPaintContribution>();        // WorldData ペイント(スタンプ → CPU で塗る → GPU へ写す)+ Undo
            services.AddSingleton<IModuleContribution, PlacementLiveBakeContribution>();   // 焼き込み配置を地形の編集に追従(ライブ差分焼き + 保存で確定。§13.17)
            services.AddSingleton<IModuleContribution, FoliageBrushContribution>();        // 植生インスタンスブラシ(置く/消す → FoliagePaintedComponent)
            services.AddSingleton<IModuleContribution, ScenePropertyDirtyContribution>(); // detail → document
            services.AddSingleton<IModuleContribution, EntityContribution>();
            services.AddSingleton<IModuleContribution, ImportIntoLevelContribution>();
            // インポート設定ダイアログ。Core の契約(IImportOptionsPrompt)の UI 実装。
            // CLI 構成には登録されない → 呼び出し側は無対話にフォールバックする。
            services.AddSingleton<Core.Assets.IImportOptionsPrompt, Import.ImportOptionsPrompt>();
            // インポート元の外部更新(SVN 等)検知 → 再インポート提案。
            services.AddSingleton<IModuleContribution, Import.SourceChangeWatchContribution>();
        }
    }
}
