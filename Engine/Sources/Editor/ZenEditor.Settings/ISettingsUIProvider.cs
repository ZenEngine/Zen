using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Settings
{
    /// <summary>
    /// 設定クラスがエディタの環境設定(Preferences)UI に**表示**されることを宣言するインターフェース。
    /// 保存(<see cref="SettingsFileAttribute"/>)とは独立した関心で、これを実装したクラスだけが
    /// Preferences に現れる(実装しなければ保存はされても UI には出ない)。
    /// 将来 <c>ObservableObject</c> を基底にしても両立できるよう、基底クラスではなくインターフェースにしている。
    /// </summary>
    public interface ISettingsUIProvider
    {
        /// <summary>Preferences ツリーでの表示名(ページ名)。</summary>
        string SettingsTitle { get; }

        /// <summary>ツリーのカテゴリ(例 "General"。null/空 ならトップレベル)。</summary>
        string? SettingsCategory => null;

        /// <summary>並び順(小さいほど上)。</summary>
        int SettingsOrder => 0;
    }
}
