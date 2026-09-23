using System;

using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Settings
{
    /// <summary>設定クラスの保存先ファイル(層)の種別。</summary>
    public enum SettingsFileType
    {
        /// <summary>エディタ共通(エディタのインストール/アプリ単位)。</summary>
        Editor,

        /// <summary>プロジェクト単位。</summary>
        PerProject,

        /// <summary>ユーザー単位。</summary>
        PerUser,
    }

    /// <summary>
    /// 設定クラスの**保存**先ファイル種別を指定する(永続化のみ)。セクション名はクラス名。
    /// エディタの環境設定 UI への**表示**は別関心で、<see cref="ISettingsUIProvider"/> の実装で宣言する。
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, AllowMultiple = false)]
    public sealed class SettingsFileAttribute : Attribute
    {
        public SettingsFileAttribute(SettingsFileType type) => Type = type;

        public SettingsFileType Type { get; }

        /// <summary>
        /// <see cref="SettingsFileType.PerProject"/> の保存先ファイル名(拡張子なし。プロジェクトの Config/ 直下)。
        /// 未指定 = "ProjectEditor"(エディタのプロジェクト設定)。例: ゲームの設定は "Game"(= Config/Game.toml。cook が読む)。
        /// </summary>
        public string? FileName { get; set; }
    }
}
