using System.Collections.Generic;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.Plugins;
using ZenEditor.ContentsBrowser.Services;
using ZenEditor.Core;
using ZenEditor.Core.Modules;
using ZenEditor.DetailPanel;
using ZenEditor.SceneOutliner;
using ZenEditor.Scripting;

namespace ZenEditor.App
{
    internal static class ServiceConfig
    {
        /// <summary>
        /// 本体モジュール群を列挙する。各モジュール(.csproj)が自分のサービスを所有して登録する。
        /// プラグインの RegisterServices はこの後に呼ばれる。
        /// </summary>
        public static IReadOnlyList<IModule> CreateModules() => new IModule[]
        {
            new CoreModule(),
            new ContentBrowserModule(),
            new SceneOutlinerModule(),
            new DetailPanelModule(),
            new ScriptingModule(),
            new AppModule(),
            new CoreEditorModule(), // 本体の拡張貢献(コマンド/キーマップ/メニュー)
        };

        /// <summary>全モジュールのサービスを登録する。</summary>
        public static void RegisterModules(IServiceCollection services)
        {
            ModuleManager.RegisterAll(services, CreateModules());
        }
    }
}
