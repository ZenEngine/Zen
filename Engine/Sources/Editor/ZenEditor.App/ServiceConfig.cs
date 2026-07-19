using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.App
{
    internal static class ServiceConfig
    {
        /// <summary>
        /// フルエディタ用: 共有データ層 → エディタ専用モジュール(UI/スクリプト)の順に登録する。
        ///
        /// モジュールは **自己登録**(<see cref="ModuleAttribute"/> + <see cref="ModuleDiscovery"/> のアセンブリ走査)で発見する
        /// —— 中央の手書きリストは持たない(追加は「プロジェクト + <c>[Module(kind)]</c>」だけ)。編集者は
        /// **Runtime(コンテンツドメイン)+ Editor(UI)の両方**を走査する(CLI は Runtime のみ)。
        /// データ層(<see cref="DataModules"/>=cook/import と AOT ヘッドレスで共有)は反射走査を持ち込まず明示のまま。
        /// 順序: 発見は型 FullName で決定的にソート。Contribute 順に依存する箇所は作らない
        /// (New Asset は開いた時に列挙する動的メニュー化済み)。
        /// </summary>
        public static void RegisterModules(IServiceCollection services)
        {
            // データ層: ヘッドレス(cook/import CLI)と共有する単一の真実(Avalonia/Python 非依存)。
            ModuleManager.RegisterAll(services, DataModules.Create());
            // ドメイン(Runtime)+ エディタ UI(Editor)を [Module(kind)] 走査で自己登録。
            ModuleManager.RegisterAll(services, ModuleDiscovery.Discover(ModuleKind.Runtime, ModuleKind.Editor));
        }
    }
}
