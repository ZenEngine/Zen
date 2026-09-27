using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;

using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Settings
{
    /// <summary>
    /// 環境設定(Preferences)に出す設定ページ(<see cref="ISettingsUIProvider"/> 実装クラス)の発見。
    /// 「保存される設定」と「UI に出る設定」を分けるためのゲート。
    /// </summary>
    /// <summary>設定ページの置き場(ウィンドウ)。</summary>
    public enum SettingsScope
    {
        /// <summary>エディタ設定(個人・エディタ単位の好み。PerUser / Editor)。</summary>
        Editor,

        /// <summary>ゲーム設定(プロジェクト単位 = チームで共有し、cook / ランタイムが読む。PerProject)。</summary>
        Game,
    }

    public static class SettingsCatalog
    {
        /// <summary>
        /// ページの置き場は保存先の種類で決める(個別に書き分けない): プロジェクト単位(<see cref="SettingsFileType.PerProject"/>)
        /// = ゲーム設定、それ以外(個人・エディタ単位)= エディタ設定。
        /// </summary>
        public static SettingsScope ScopeOf(Type type) =>
            ConfigService.SettingsFileTypeOf(type) == SettingsFileType.PerProject ? SettingsScope.Game : SettingsScope.Editor;

        /// <summary>置き場を指定して発見する(<see cref="Discover(Assembly[])"/> を <see cref="ScopeOf"/> で絞る)。</summary>
        public static IReadOnlyList<Type> Discover(SettingsScope scope, params Assembly[] assemblies) =>
            Discover(assemblies).Where(t => ScopeOf(t) == scope).ToList();

        /// <summary>この型が Preferences に表示される(<see cref="ISettingsUIProvider"/> を実装している)か。</summary>
        public static bool IsUIVisible(Type type) => typeof(ISettingsUIProvider).IsAssignableFrom(type);

        /// <summary>指定アセンブリ内の表示対象設定クラス(public・引数なしで生成可能)を並び順で返す。</summary>
        public static IReadOnlyList<Type> Discover(params Assembly[] assemblies) =>
            assemblies.SelectMany(SafeGetTypes)
                .Where(t => t is { IsClass: true, IsAbstract: false }
                    && IsUIVisible(t)
                    && t.GetConstructor(Type.EmptyTypes) != null)
                .OrderBy(OrderOf)
                .ToList();

        private static int OrderOf(Type t) =>
            Activator.CreateInstance(t) is ISettingsUIProvider p ? p.SettingsOrder : 0;

        private static IEnumerable<Type> SafeGetTypes(Assembly a)
        {
            try { return a.GetTypes(); }
            catch (ReflectionTypeLoadException ex) { return ex.Types.Where(t => t != null)!; }
        }
    }
}
