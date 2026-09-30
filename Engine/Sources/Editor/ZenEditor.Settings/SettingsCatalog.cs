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
    /// <summary>設定ページの置き場(ウィンドウ)= 誰と共有するか(Docs/Design/EditorSettings.md §2 軸 A)。</summary>
    public enum SettingsScope
    {
        /// <summary>Editor Preferences(個人の設定。PerUser / Editor)。</summary>
        Editor,

        /// <summary>Project Settings(プロジェクトで共有する設定。PerProject。中は使い道 = <see cref="SettingsUsage"/> で見出しを分ける)。</summary>
        Project,
    }

    public static class SettingsCatalog
    {
        /// <summary>
        /// ページの置き場は保存先の種類で決める(個別に書き分けない): プロジェクト単位(<see cref="SettingsFileType.PerProject"/>)
        /// = Project Settings、それ以外(個人)= Editor Preferences。
        /// </summary>
        public static SettingsScope ScopeOf(Type type) =>
            ConfigService.SettingsFileTypeOf(type) == SettingsFileType.PerProject ? SettingsScope.Project : SettingsScope.Editor;

        /// <summary>設定の使い道(<see cref="SettingsUsageAttribute"/>。省略 = <see cref="SettingsUsage.Authoring"/>)。</summary>
        public static SettingsUsage UsageOf(Type type) =>
            ((SettingsUsageAttribute?)Attribute.GetCustomAttribute(type, typeof(SettingsUsageAttribute)))?.Usage ?? SettingsUsage.Authoring;

        /// <summary>
        /// 置き場と使い道の組み合わせの規則違反(Docs/Design/EditorSettings.md §2)。空 = 正しい。
        /// 共有の設定は使い道の宣言が必須 / 個人の設定は Cook・Game を宣言できない。保存先は実効値(属性なし = PerUser)で判定する。
        /// </summary>
        public static string? RuleViolationOf(Type type)
        {
            bool declared = Attribute.IsDefined(type, typeof(SettingsUsageAttribute));
            SettingsUsage usage = UsageOf(type);
            if (ConfigService.SettingsFileTypeOf(type) == SettingsFileType.PerProject)
            {
                return declared ? null : $"{type.FullName}: 共有の設定([SettingsFile(PerProject)])は [SettingsUsage] が必須";
            }
            return usage is SettingsUsage.Cook or SettingsUsage.Game
                ? $"{type.FullName}: 個人の設定は SettingsUsage.{usage} を宣言できない(人によって cook / ゲームの結果が変わる)"
                : null;
        }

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
