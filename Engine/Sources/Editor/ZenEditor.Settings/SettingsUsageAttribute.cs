using System;

namespace ZenEditor.Settings
{
    /// <summary>
    /// 設定が何のためのものか(Docs/Design/EditorSettings.md §2 軸 B)。境界は「どのプロセスが読むか」ではなく
    /// 「配布するゲームの一部か、制作のためのものか」。
    /// </summary>
    public enum SettingsUsage
    {
        /// <summary>制作・プレビューのため(配布物にも cook の産物にも影響しない。埋め込みランタイムへ送るプレビュー用の値も含む)。</summary>
        Authoring,

        /// <summary>cook が読み、産物が変わる。配布するゲームが設定として読むものではない(例: 地形の属性表)。</summary>
        Cook,

        /// <summary>配布するゲームの設定(cook が ProjectSettingsProduct へ焼き、スタンドアロンが読む。PIE へはエディタが送る)。</summary>
        Game,
    }

    /// <summary>
    /// 設定クラスの使い道(<see cref="SettingsUsage"/>)。<see cref="SettingsFileType.PerProject"/> の設定には必須、
    /// 個人の設定(<see cref="SettingsFileType.PerUser"/> / <see cref="SettingsFileType.Editor"/>)は省略 = <see cref="SettingsUsage.Authoring"/>
    /// で、<see cref="SettingsUsage.Cook"/> / <see cref="SettingsUsage.Game"/> は宣言できない(人によって cook やゲームの結果が変わるため)。
    /// どちらもテストで強制する。
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, AllowMultiple = false)]
    public sealed class SettingsUsageAttribute : Attribute
    {
        public SettingsUsageAttribute(SettingsUsage usage) => Usage = usage;

        public SettingsUsage Usage { get; }
    }
}
