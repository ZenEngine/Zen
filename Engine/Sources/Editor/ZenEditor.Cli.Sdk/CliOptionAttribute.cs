using System;

namespace ZenEditor.Cli.Sdk
{
    /// <summary>オプション(<c>--name</c>)として束縛するプロパティの目印。</summary>
    [AttributeUsage(AttributeTargets.Property, Inherited = false, AllowMultiple = false)]
    public sealed class CliOptionAttribute : Attribute
    {
        /// <param name="name">オプション名(例 "--out")。</param>
        public CliOptionAttribute(string name) => Name = name;

        public string Name { get; }

        public string? Description { get; set; }
    }
}
