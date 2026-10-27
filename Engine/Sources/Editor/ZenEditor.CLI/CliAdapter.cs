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
            bool refill = HasLeadingOptionalPositional(binding);
            foreach (OperationParameter p in binding.Parameters)
            {
                (Symbol symbol, Func<ParseResult, object?> get) = p.IsOption ? MakeOption(p) : MakeArgument(p, refill);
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
                var raw = new object?[getters.Count];
                for (int i = 0; i < getters.Count; i++)
                {
                    try
                    {
                        raw[i] = getters[i].Get(parse);
                    }
                    catch (FormatException e)
                    {
                        // 配列の引数(座標・矩形・点列)の書式違い。System.CommandLine の外で変換しているので、ここで終了コード 2 に揃える。
                        return output.Write(OperationOutcome.Failure(descriptor, new OperationError(
                            OperationErrorKind.InvalidArguments, $"{getters[i].Parameter.CliName}: {e.Message}", ExitCode: OperationExitCode.InvalidArguments)));
                    }
                }
                if (refill)
                {
                    RefillPositionals(getters.Select(g => g.Parameter).ToArray(), raw);
                }
                var values = new Dictionary<string, object?>(StringComparer.Ordinal);
                for (int i = 0; i < getters.Count; i++)
                {
                    OperationParameter p = getters[i].Parameter;
                    if (raw[i] != null)
                    {
                        values[p.PropertyName] = raw[i];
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

        private static (Symbol, Func<ParseResult, object?>) MakeArgument(OperationParameter p, bool refill) => p.Kind switch
        {
            ParameterKind.String => Arg<string>(p, refill),
            ParameterKind.Int32 => Arg<int>(p, refill),
            ParameterKind.Int64 => Arg<long>(p, refill),
            ParameterKind.Double => Arg<double>(p, refill),
            ParameterKind.Boolean => Arg<bool>(p, refill),
            ParameterKind.StringArray => Arg<string[]>(p, refill),
            ParameterKind.Int32Array => Converted(Arg<string>(p, refill), CliValueParser.Int32Array),
            ParameterKind.DoubleArray => Converted(Arg<string>(p, refill), CliValueParser.DoubleArray),
            ParameterKind.DoubleArrayList => Converted(Arg<string>(p, refill), CliValueParser.DoubleArrayList),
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

        private static (Symbol, Func<ParseResult, object?>) Arg<T>(OperationParameter p, bool refill)
        {
            var argument = new Argument<T>(p.CliName) { Description = p.Description };
            if (!p.Required || refill)
            {
                argument.Arity = ArgumentArity.ZeroOrOne; // 省略時は record の既定値(詰め直す形では必須のものも一旦省略可で受ける)
            }
            return (argument, parse => parse.GetResult(argument) is { Implicit: false } ? parse.GetValue(argument) : null);
        }

        /// <summary>
        /// 省略可能な位置引数の後に必須の位置引数が続く形か(<c>world find-entity [asset] &lt;query&gt;</c>。Operations.md §2)。
        /// System.CommandLine は左から詰めるので、この形は <see cref="RefillPositionals"/> で必須のものから埋め直す。文字列の位置引数に限る
        /// (値を別の位置へ移すため。他の型を混ぜた契約は組み立て時に失敗させる)。
        /// </summary>
        internal static bool HasLeadingOptionalPositional(IOperationBinding binding)
        {
            OperationParameter[] positionals = binding.Parameters.Where(p => !p.IsOption).ToArray();
            bool seenOptional = false;
            bool refill = false;
            foreach (OperationParameter p in positionals)
            {
                seenOptional |= !p.Required;
                refill |= seenOptional && p.Required;
            }
            if (refill && positionals.Any(p => p.Kind != ParameterKind.String))
            {
                throw new InvalidOperationException(
                    $"{binding.OperationName}: an optional positional argument before a required one is supported only when every positional argument is a string.");
            }
            return refill;
        }

        /// <summary>
        /// 位置引数の詰め直し。与えられた値(System.CommandLine が左から詰めたもの)を、必須の位置に足りるように配り直す: 省略可能な位置は、
        /// 残りの値が残りの必須の数より多いときだけ取る(<c>[asset] &lt;query&gt;</c> に 1 個なら query、2 個なら asset と query)。
        /// オプションの位置(<see cref="OperationParameter.IsOption"/>)は触らない。
        /// </summary>
        internal static void RefillPositionals(IReadOnlyList<OperationParameter> parameters, object?[] raw)
        {
            var slots = new List<int>();
            var given = new List<object?>();
            for (int i = 0; i < parameters.Count; i++)
            {
                if (parameters[i].IsOption)
                {
                    continue;
                }
                slots.Add(i);
                if (raw[i] != null)
                {
                    given.Add(raw[i]);
                }
            }
            int remainingRequired = slots.Count(i => parameters[i].Required);
            int next = 0;
            foreach (int slot in slots)
            {
                int remaining = given.Count - next;
                bool take;
                if (parameters[slot].Required)
                {
                    remainingRequired--;
                    take = remaining > 0;
                }
                else
                {
                    take = remaining > remainingRequired;
                }
                raw[slot] = take ? given[next++] : null;
            }
        }
    }
}
