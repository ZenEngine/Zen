using System;
using System.IO;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Viewport;
using ZenEditor.Core;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;
using ZenEditor.Reflection.Mock;

namespace ZenEditor.App
{
    /// <summary>ホスト(App)が提供するサービスと拡張基盤を登録するモジュール。</summary>
    public sealed class AppModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // 拡張基盤（ホストが所有）。コマンド/キーマップ/文脈キーは中央の単一データ源。
            services.AddSingleton<ICommandRegistry, CommandRegistry>();
            services.AddSingleton<IKeymap, Keymap>();
            services.AddSingleton<IContextKeyService, ContextKeyService>();
            services.AddSingleton<IMenuService, MenuService>();
            services.AddSingleton<IAssetEditorService, AssetEditorService>();

            // リフレクションのスキーマ(Details パネル等で共有する単一インスタンス)。
            services.AddSingleton<TypeRegistry>(_ => MockSchemaProvider.Build());
            // アウトライナーは Core の SceneOutlinerDataSource(ISceneService 駆動)を使う。
            // MockSceneDataSource での上書きは廃止(以前はこれが後勝ちで SceneOutlinerDataSource を潰していた)。

            // 設定(TOML)。User 層が書き込み先、Engine/Project 層は読み取り専用の下位層(あれば上書き元)。
            services.AddSingleton<IConfigService>(_ =>
                // User(書込み可)= Project/Saved、Engine = 同梱の既定、Project = Project/Config。
                new ConfigService(
                    Path.Combine(EditorPaths.SavedDir, "UserEditor.toml"),
                    new[]
                    {
                        Path.Combine(EditorPaths.EngineDir, "EngineEditor.toml"),
                        Path.Combine(EditorPaths.ConfigDir, "ProjectEditor.toml"),
                    }));

            // ホスト固有
            services.AddSingleton<RuntimeChannel>(); // ランタイム⇔エディタの生 TCP チャネル
            services.AddSingleton<ViewportService>();
            services.AddSingleton<LogPanelViewModel>();
            services.AddSingleton<HistoryPanelViewModel>();
            services.AddSingleton<MainWindowViewModel>();
        }
    }
}
