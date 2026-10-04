using System;
using System.Collections.Generic;

namespace ZenEditor.Operations
{
    /// <summary>CLI 束縛で受け付ける値型(生成器が検証する。Docs/Design/Operations.md §2)。</summary>
    public enum ParameterKind
    {
        String,
        Int32,
        Int64,
        Double,
        Boolean,
        StringArray,
        /// <summary><c>int[]</c>(矩形など)。CLI では "1,2,3,4"。</summary>
        Int32Array,
        /// <summary><c>double[]</c>(座標・倍率の列)。CLI では "1,2.5,3"。</summary>
        DoubleArray,
        /// <summary><c>double[][]</c>(点列)。CLI では "x,y,z;x,y,z"。</summary>
        DoubleArrayList,
    }

    /// <summary>request record のプロパティ 1 個の CLI 束縛情報(<c>[Argument]</c> / <c>[Option]</c>)。</summary>
    public sealed record OperationParameter(
        string PropertyName,
        string CliName,
        bool IsOption,
        ParameterKind Kind,
        bool Nullable,
        bool Required,
        string? Description);

    /// <summary>
    /// 1 operation 分の CLI 束縛。**ソースジェネレータが生成**し、名前→値の辞書から request record を
    /// 反射なしで構築する。System.CommandLine への変換は zen.exe 側の CliAdapter が行う(契約側は依存ゼロ)。
    /// </summary>
    public interface IOperationBinding
    {
        string OperationName { get; }

        Type RequestType { get; }

        IReadOnlyList<OperationParameter> Parameters { get; }

        /// <summary>値は <see cref="ParameterKind"/> に対応する CLR 型(未指定は含めないか null)。</summary>
        object Bind(IReadOnlyDictionary<string, object?> values);
    }

    /// <summary>1 アセンブリ分の生成 binding の入口(生成器が <c>[assembly: OperationBindings]</c> で指す)。</summary>
    public interface IOperationBindingProvider
    {
        IReadOnlyList<IOperationBinding> Bindings { get; }
    }

    [AttributeUsage(AttributeTargets.Assembly, Inherited = false, AllowMultiple = false)]
    public sealed class OperationBindingsAttribute : Attribute
    {
        public OperationBindingsAttribute(Type providerType) => ProviderType = providerType;

        public Type ProviderType { get; }
    }
}
