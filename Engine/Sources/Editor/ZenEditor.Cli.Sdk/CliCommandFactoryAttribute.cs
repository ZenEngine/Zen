using System;

namespace ZenEditor.Cli.Sdk
{
    /// <summary>
    /// 生成された <see cref="ICliCommandFactory"/> をアセンブリ単位で指すマーカー(ソースジェネレータが付与)。
    /// ホストはロード済みアセンブリのこの属性を 1 回読み、factory を 1 回生成して
    /// <see cref="ICliCommandFactory.Create"/> を呼ぶ(型走査しない)。
    /// </summary>
    [AttributeUsage(AttributeTargets.Assembly, Inherited = false, AllowMultiple = false)]
    public sealed class CliCommandFactoryAttribute : Attribute
    {
        public CliCommandFactoryAttribute(Type factoryType) => FactoryType = factoryType;

        public Type FactoryType { get; }
    }
}
