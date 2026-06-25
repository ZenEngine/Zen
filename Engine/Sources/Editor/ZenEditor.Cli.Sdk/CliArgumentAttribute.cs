using System;

namespace ZenEditor.Cli.Sdk
{
    /// <summary>位置引数として束縛するプロパティの目印。</summary>
    [AttributeUsage(AttributeTargets.Property, Inherited = false, AllowMultiple = false)]
    public sealed class CliArgumentAttribute : Attribute
    {
        public CliArgumentAttribute(string? name = null) => Name = name;

        /// <summary>引数名(ヘルプ表示)。未指定ならプロパティ名。</summary>
        public string? Name { get; }

        public string? Description { get; set; }
    }
}
