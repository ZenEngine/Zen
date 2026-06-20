using System;

namespace ZenEditor.Reflection.Config
{
    /// <summary>
    /// 設定プロパティとしてシリアライズ/編集対象にすることを示す。これが付いたメンバだけが
    /// TOML に出力され、PropertyGrid に表示される(UE の UPROPERTY(Config) 相当)。
    /// 表示メタ(カテゴリ・範囲・ツールチップ)も任意で持てる。
    /// </summary>
    [AttributeUsage(AttributeTargets.Property, AllowMultiple = false)]
    public sealed class ConfigAttribute : Attribute
    {
        public string? Category { get; init; }
        public string? DisplayName { get; init; }
        public string? Tooltip { get; init; }

        /// <summary>数値の下限/上限(未指定は NaN)。<see cref="Property.Meta"/> の ClampMin/ClampMax へ。</summary>
        public double Min { get; init; } = double.NaN;
        public double Max { get; init; } = double.NaN;

        /// <summary>表示のみ(編集不可)。</summary>
        public bool ReadOnly { get; init; }
    }

    /// <summary>
    /// 設定クラスの TOML テーブルパスを指定する("Editor.Viewport" → [Editor.Viewport] に入れ子)。
    /// 未指定ならクラス名を使う。
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, AllowMultiple = false)]
    public sealed class ConfigSectionAttribute : Attribute
    {
        public ConfigSectionAttribute(string path) => Path = path;

        public string Path { get; }
    }
}
