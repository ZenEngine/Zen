using System;
using System.IO;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.Scene;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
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

            // リフレクションのスキーマ(Outliner データ源と Details で共有する単一インスタンス)。
            services.AddSingleton<TypeRegistry>(_ => MockSchemaProvider.Build());
            // 実務レベルのテストシーンを供給(Core の Dummy を上書き。最後の登録が優先)。
            services.AddSingleton<IOutlinerDataSource, MockSceneDataSource>();

            // 設定(TOML)。User 層が書き込み先、Engine/Project 層は読み取り専用の下位層(あれば上書き元)。
            services.AddSingleton<IConfigService>(_ =>
            {
                string dir = AppContext.BaseDirectory;
                return new ConfigService(
                    Path.Combine(dir, "UserEditor.toml"),
                    new[]
                    {
                        Path.Combine(dir, "EngineEditor.toml"),
                        Path.Combine(dir, "ProjectEditor.toml"),
                    });
            });

            // ホスト固有
            services.AddSingleton<RuntimeIpc>();
            services.AddSingleton<ViewportService>();
            services.AddSingleton<LogPanelViewModel>();
            services.AddSingleton<HistoryPanelViewModel>();
            services.AddSingleton<MainWindowViewModel>();
        }
    }
}
