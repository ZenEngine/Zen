using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.Plugins.Contributions;
using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;

namespace ZenEditor.App.Plugins
{
    /// <summary>
    /// エディタ本体機能の貢献(<see cref="IModuleContribution"/>)を登録する第一級モジュール（dogfooding）。
    /// 配線そのものは機能ごとの貢献クラスが、ctor 注入された依存で行う（locator なし）。
    /// </summary>
    internal sealed class CoreEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, AssetEditorsContribution>();
            services.AddSingleton<IModuleContribution, CoreShellContribution>();
            services.AddSingleton<IModuleContribution, ViewportContribution>();
            services.AddSingleton<IModuleContribution, OutlinerContribution>();
            services.AddSingleton<IModuleContribution, OutlinerStressContribution>();
            services.AddSingleton<IModuleContribution, DetailsContribution>();
            services.AddSingleton<IModuleContribution, ContentBrowserContribution>();
            services.AddSingleton<IModuleContribution, ReferenceViewerContribution>(); // 右クリック > Reference Viewer

            services.AddSingleton<IModuleContribution, EntityContribution>();
            services.AddSingleton<IModuleContribution, ImportIntoLevelContribution>();
            services.AddSingleton<IModuleContribution, ScenePropertyDirtyContribution>();
            services.AddSingleton<IModuleContribution, DetailPanelRefreshContribution>(); // document 編集(Undo 含む)→ 詳細パネル反映
            services.AddSingleton<IModuleContribution, SceneSyncContribution>();
            services.AddSingleton<IModuleContribution, SelectionSyncContribution>(); // 選択⇔ランタイム(ピック/アウトライン)
            services.AddSingleton<IModuleContribution, GizmoTransformSyncContribution>(); // ギズモ書き戻し(ランタイム → エディタ)
            services.AddSingleton<IModuleContribution, RenderGraphDumpContribution>(); // Tools > RenderGraph Dump (HTML)
            services.AddSingleton<IModuleContribution, ScriptingContribution>(); // Tools > Scripts(New C# Script/Build/IDE + schema ライブ反映)
        }
    }
}
