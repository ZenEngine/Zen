using System.Collections.Generic;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.Plugins;
using ZenEditor.ContentsBrowser.Services;
using ZenEditor.Core.Modules;
using ZenEditor.DetailPanel;
using ZenEditor.SceneOutliner;
using ZenEditor.Scripting;

namespace ZenEditor.App
{
    internal static class ServiceConfig
    {
        /// <summary>
        /// フルエディタ専用モジュール: スクリプト(JIT/Python・非UI)+ プレゼンテーション(Avalonia)。
        /// データ層は <see cref="DataModules"/>(Core)が持ち、ヘッドレス(cook/import CLI)と共有する。
        /// </summary>
        private static IReadOnlyList<IModule> CreateEditorModules() => new IModule[]
        {
            new ScriptingModule(),
            new ContentBrowserModule(),
            new SceneOutlinerModule(),
            new DetailPanelModule(),
            new AppModule(),
            new CoreEditorModule(), // 本体の拡張貢献(コマンド/キーマップ/メニュー)
        };

        /// <summary>フルエディタ用: 共有データ層 → エディタ専用(Script + UI)の順に登録する。</summary>
        public static void RegisterModules(IServiceCollection services)
        {
            // データ層: ヘッドレス(cook/import CLI)と共有する単一の真実(Avalonia/Python 非依存)。
            ModuleManager.RegisterAll(services, DataModules.Create());
            ModuleManager.RegisterAll(services, CreateEditorModules());
        }
    }
}
