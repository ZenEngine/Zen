using System;

namespace ZenEditor.Cli.Sdk
{
    /// <summary>
    /// コマンドクラスの目印 + ソースジェネレータのトリガ。クラスは <see cref="ICliCommand"/> を実装し、
    /// 依存は<b>コンストラクタ注入</b>、引数/オプションは <see cref="CliArgumentAttribute"/> /
    /// <see cref="CliOptionAttribute"/> 付きプロパティで宣言する(System.CommandLine は作者が書かない)。
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, Inherited = false, AllowMultiple = false)]
    public sealed class CliCommandAttribute : Attribute
    {
        public CliCommandAttribute(string? name = null) => Name = name;

        /// <summary>コマンド名(例 "cook")。未指定ならクラス名から導出("CookCommand" → "cook")。</summary>
        public string? Name { get; }

        /// <summary>ヘルプ説明。</summary>
        public string? Description { get; set; }
    }
}
