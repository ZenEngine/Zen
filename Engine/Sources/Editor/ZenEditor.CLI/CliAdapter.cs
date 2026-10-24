using System;
using System.Collections.Generic;
using System.CommandLine;
using System.CommandLine.Parsing;
using System.Linq;
using System.Reflection;
using System.Threading.Tasks;
using ZenEditor.Operations;

namespace ZenEditor.CLI
{
    /// <summary>
    /// operation 表 → System.CommandLine の投影。<c>group.name</c> は <c>zen group name</c>(group はサブコマンド階層)、
    /// group なしは <c>zen name</c>。引数/オプションは生成 binding(<see cref="IOperationBinding"/>)の宣言から組み、
    /// 実行時は値辞書 → binding.Bind → dispatcher → <see cref="CliOutput"/>。CLI 固有の知識はこのクラスに閉じる。
    /// </summary>
    internal static class CliAdapter
    {
        public delegate Task<OperationOutcome> Dispatcher(OperationDescriptor descriptor, object request);

        /// <summary>ロード済みアセンブリの <c>[assembly: OperationBindings]</c>(生成)から binding を集める。型走査しない。</summary>
        public static IReadOnlyDictionary<string, IOperationBinding> CollectBindings(IEnumerable<Assembly> assemblies)
        {
            var result = new Dictionary<string, IOperationBinding>(StringComparer.Ordinal);
            foreach (Assembly asm in assemblies)
            {
                OperationBindingsAttribute? attr = asm.GetCustomAttribute<OperationBindingsAttribute>();
                if (attr?.ProviderType is { } providerType
                    && Activator.CreateInstance(providerType) is IOperationBindingProvider provider)
                {
                    foreach (IOperationBinding binding in provider.Bindings)
                    {
                        result[binding.OperationName] = binding;
                    }
                }
            }
            return result;
        }

        public static void Populate(
            RootCommand root, OperationCatalog catalog, IReadOnlyDictionary<string, IOperationBinding> bindings,
            Dispatcher dispatch, CliOutput output)
        {
            var groups = new Dictionary<string, Command>(StringComparer.Ordinal);
            foreach (OperationDescriptor descriptor in catalog.All)
            {
                if (!bindings.TryGetValue(descriptor.Name, out IOperationBinding? binding))
                {
                    continue; // 生成 binding が無い(= 生成器が診断で落としたか、契約アセンブリに生成器が付いていない)。
                }
                Command parent = descriptor.Group.Length == 0 ? root : GroupCommand(root, groups, descriptor.Group);
                parent.Subcommands.Add(Build(descriptor, binding, dispatch, output));
            }
        }

        private static Command GroupCommand(RootCommand root, Dictionary<string, Command> groups, string group)
        {
            if (groups.TryGetValue(group, out Command? existing))
            {
                return existing;
            }
            int dot = group.LastIndexOf('.');
            Command parent = dot < 0 ? root : GroupCommand(root, groups, group.Substring(0, dot));
            var command = new Command(dot < 0 ? group : group.Substring(dot + 1));
            parent.Subcommands.Add(command);
            groups[group] = command;
            return command;
        }

        private static Command Build(OperationDescriptor descriptor, IOperationBinding binding, Dispatcher dispatch, CliOutput output)
        {
            var command = new Command(descriptor.Leaf, descriptor.Description);
            var getters = new List<(OperationParameter Parameter, Func<ParseResult, object?> Get)>();
            foreach (OperationParameter p in binding.Parameters)
            {
                (Symbol symbol, Func<ParseResult, object?> get) = p.IsOption ? MakeOption(p) : MakeArgument(p);
                if (symbol is Option option)
                {
                    command.Options.Add(option);
                }
                else
                {
                    command.Arguments.Add((Argument)symbol);
                }
                getters.Add((p, get));
            }

            command.SetAction(async (ParseResult parse, System.Threading.CancellationToken _) =>
            {
                var values = new Dictionary<string, object?>(StringComparer.Ordinal);
                foreach ((OperationParameter p, Func<ParseResult, object?> get) in getters)
                {
                    object? value;
                    try
                    {
                        value = get(parse);
                    }
                    catch (FormatException e)
                    {
                        // 配列の引数(座標・矩形・点列)の書式違い。System.CommandLine の外で変換しているので、ここで終了コード 2 に揃える。
                        return output.Write(OperationOutcome.Failure(descriptor, new OperationError(
                            OperationErrorKind.InvalidArguments, $"{p.CliName}: {e.Message}", ExitCode: OperationExitCode.InvalidArguments)));
                    }
                    if (value != null)
                    {
                        values[p.PropertyName] = value;
                    }
                    else if (p.Required)
                    {
                        // Required は System.CommandLine に任せず自前検査(終了コード 2 と envelope を統一するため)。
                        return output.Write(OperationOutcome.Failure(descriptor, new OperationError(
                            OperationErrorKind.InvalidArguments, $"{p.CliName} is required.", ExitCode: OperationExitCode.InvalidArguments)));
                    }
                }
                object request = binding.Bind(values);
                OperationOutcome outcome = await dispatch(descriptor, request);
                return output.Write(outcome);
            });
            return command;
        }

        // 値の取り出しは型付き API しか無いので、symbol と getter を対で作って型をここに閉じ込める。
        private static (Symbol, Func<ParseResult, object?>) MakeOption(OperationParameter p) => p.Kind switch
        {
            ParameterKind.String => Opt<string?>(p),
            ParameterKind.Int32 => Opt<int?>(p),
            ParameterKind.Int64 => Opt<long?>(p),
            ParameterKind.Double => Opt<double?>(p),
            ParameterKind.Boolean => Opt<bool>(p),
            ParameterKind.StringArray => Opt<string[]?>(p),
            ParameterKind.Int32Array => Converted(Opt<string?>(p), CliValueParser.Int32Array),
            ParameterKind.DoubleArray => Converted(Opt<string?>(p), CliValueParser.DoubleArray),
            ParameterKind.DoubleArrayList => Converted(Opt<string?>(p), CliValueParser.DoubleArrayList),
            _ => throw new NotSupportedException(p.Kind.ToString()),
        };

        private static (Symbol, Func<ParseResult, object?>) MakeArgument(OperationParameter p) => p.Kind switch
        {
            ParameterKind.String => Arg<string>(p),
            ParameterKind.Int32 => Arg<int>(p),
            ParameterKind.Int64 => Arg<long>(p),
            ParameterKind.Double => Arg<double>(p),
            ParameterKind.Boolean => Arg<bool>(p),
            ParameterKind.StringArray => Arg<string[]>(p),
            ParameterKind.Int32Array => Converted(Arg<string>(p), CliValueParser.Int32Array),
            ParameterKind.DoubleArray => Converted(Arg<string>(p), CliValueParser.DoubleArray),
            ParameterKind.DoubleArrayList => Converted(Arg<string>(p), CliValueParser.DoubleArrayList),
            _ => throw new NotSupportedException(p.Kind.ToString()),
        };

        // 配列の値はコマンドラインでは 1 個の文字列("1,2,3" / "x,y,z;x,y,z" / JSON)で受け、ここで契約の型へ変換する
        // (契約とハンドラは文字列の書式を知らない。MCP / JSON-RPC は JSON の配列のまま)。書式違いは FormatException。
        private static (Symbol, Func<ParseResult, object?>) Converted<T>((Symbol Symbol, Func<ParseResult, object?> Get) text, Func<string, T> convert)
            where T : class =>
            (text.Symbol, parse => text.Get(parse) is string value ? convert(value) : null);

        private static (Symbol, Func<ParseResult, object?>) Opt<T>(OperationParameter p)
        {
            var option = new Option<T>(p.CliName) { Description = p.Description };
            if (typeof(T) == typeof(string[]))
            {
                option.AllowMultipleArgumentsPerToken = true;
            }
            // 未指定は null(bool 含む)にして record の既定値を保つ(bool の既定 true が false で潰れないように)。
            return (option, parse => parse.GetResult(option) is { Implicit: false } ? parse.GetValue(option) : null);
        }

        private static (Symbol, Func<ParseResult, object?>) Arg<T>(OperationParameter p)
        {
            var argument = new Argument<T>(p.CliName) { Description = p.Description };
            if (!p.Required)
            {
                argument.Arity = ArgumentArity.ZeroOrOne; // 省略時は record の既定値
            }
            return (argument, parse => parse.GetResult(argument) is { Implicit: false } ? parse.GetValue(argument) : null);
        }
    }
}
