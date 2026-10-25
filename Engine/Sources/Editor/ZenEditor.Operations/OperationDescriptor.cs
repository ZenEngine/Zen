using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;

namespace ZenEditor.Operations
{
    /// <summary>
    /// operation 1 件のメタ(<see cref="OperationAttribute"/> + request/response 型)。
    /// CLI・JSON-RPC・MCP のすべてがこれから自分の表現を導出する。
    /// </summary>
    public sealed class OperationDescriptor
    {
        public OperationDescriptor(OperationAttribute attribute, Type requestType, Type responseType)
        {
            Name = attribute.Name;
            Description = attribute.Description ?? string.Empty;
            Target = attribute.Target;
            ReadOnly = attribute.ReadOnly;
            Timeout = attribute.TimeoutSeconds > 0 ? TimeSpan.FromSeconds(attribute.TimeoutSeconds) : System.Threading.Timeout.InfiniteTimeSpan;
            Capabilities = attribute.Capabilities;
            WritesAssets = !attribute.ReadOnly && attribute.WritesAssets;
            RunsInCallerProcess = attribute.RunsInCallerProcess;
            EditorOwnsWrites = attribute.Target == OperationTarget.Headless && WritesAssets && !RunsInCallerProcess;
            // アセットを書く op はメインスレッド(AssetManager・Undo・ブラシと同じスレッド = 直列。エディタ = UI スレッド、zen.exe = MainThreadInvoker の専用スレッド)。
            Affinity = EditorOwnsWrites && attribute.Affinity == ThreadAffinity.Any ? ThreadAffinity.Main : attribute.Affinity;
            RequestType = requestType;
            ResponseType = responseType;
            HandlerType = typeof(IOperationHandler<,>).MakeGenericType(requestType, responseType);
        }

        public string Name { get; }
        public string Description { get; }
        public OperationTarget Target { get; }
        public bool ReadOnly { get; }
        public ThreadAffinity Affinity { get; }
        public TimeSpan Timeout { get; }
        public IReadOnlyList<string> Capabilities { get; }
        /// <summary>アセットの正本を書く(ReadOnly でなく、WritesAssets が false でもない)。</summary>
        public bool WritesAssets { get; }
        /// <summary>アセットを書くが呼び出したプロセスで実行する(一括処理・自己起動する計測)。</summary>
        public bool RunsInCallerProcess { get; }
        /// <summary>
        /// 書き込みの持ち主はエディタ(Operations.md §3.1): Target=Headless でアセットを書き、呼び出しプロセス固定でない op。
        /// 同じプロジェクトのエディタが生きていれば振り分けがエディタへ委譲する。エディタが無いときだけ zen.exe がファイルへ書く。
        /// </summary>
        public bool EditorOwnsWrites { get; }
        public Type RequestType { get; }
        public Type ResponseType { get; }

        /// <summary><c>IOperationHandler&lt;TRequest,TResponse&gt;</c>(DI からこの型で解決する)。</summary>
        public Type HandlerType { get; }

        /// <summary>名前の group 部("scene.dump" → "scene"、group なしは空)。</summary>
        public string Group => Name.LastIndexOf('.') is var i && i >= 0 ? Name.Substring(0, i) : string.Empty;

        /// <summary>名前の末尾部("scene.dump" → "dump")。</summary>
        public string Leaf => Name.LastIndexOf('.') is var i && i >= 0 ? Name.Substring(i + 1) : Name;

        /// <summary>MCP ツール名(<c>.</c> → <c>_</c>)。</summary>
        public string McpToolName => Name.Replace('.', '_');

        /// <summary>request 型から descriptor を作る(属性・<c>IOperationRequest&lt;T&gt;</c> がなければ null)。</summary>
        public static OperationDescriptor? FromRequestType(Type requestType)
        {
            OperationAttribute? attribute = requestType.GetCustomAttribute<OperationAttribute>();
            if (attribute == null)
            {
                return null;
            }
            Type? iface = requestType.GetInterfaces().FirstOrDefault(i =>
                i.IsGenericType && i.GetGenericTypeDefinition() == typeof(IOperationRequest<>));
            return iface == null ? null : new OperationDescriptor(attribute, requestType, iface.GetGenericArguments()[0]);
        }
    }

    /// <summary>
    /// アセンブリ内の operation 表。**反射は request 型の属性読みだけ**(JIT ホスト用。AOT は生成 binding 側で同じ表を持つ)。
    /// 名前順で決定的。
    /// </summary>
    public sealed class OperationCatalog
    {
        private readonly Dictionary<string, OperationDescriptor> _byName = new(StringComparer.Ordinal);

        public IReadOnlyCollection<OperationDescriptor> All => _byName.Values.OrderBy(d => d.Name, StringComparer.Ordinal).ToArray();

        public bool TryGet(string name, out OperationDescriptor descriptor) => _byName.TryGetValue(name, out descriptor!);

        public void Add(OperationDescriptor descriptor)
        {
            if (_byName.ContainsKey(descriptor.Name))
            {
                throw new InvalidOperationException($"Operation '{descriptor.Name}' is declared twice.");
            }
            _byName.Add(descriptor.Name, descriptor);
        }

        private static readonly Dictionary<string, string> _groupDescriptions = new(StringComparer.Ordinal);

        /// <summary>group の説明([assembly: OperationGroup])。無ければ空。</summary>
        public static string DescribeGroup(string group)
        {
            lock (_groupDescriptions)
            {
                return _groupDescriptions.TryGetValue(group, out string? description) ? description : string.Empty;
            }
        }

        /// <summary>アセンブリの [OperationGroup] を集める(AddFrom が呼ぶ。テストは直接呼んでよい)。</summary>
        public static void CollectGroups(Assembly assembly)
        {
            lock (_groupDescriptions)
            {
                foreach (OperationGroupAttribute attribute in assembly.GetCustomAttributes<OperationGroupAttribute>())
                {
                    _groupDescriptions[attribute.Group] = attribute.Description;
                }
            }
        }

        public void AddFrom(Assembly assembly)
        {
            CollectGroups(assembly);
            Type[] types;
            try
            {
                types = assembly.GetTypes();
            }
            catch (ReflectionTypeLoadException ex)
            {
                types = ex.Types.Where(t => t != null).Cast<Type>().ToArray();
            }
            foreach (Type type in types)
            {
                if (OperationDescriptor.FromRequestType(type) is { } descriptor)
                {
                    Add(descriptor);
                }
            }
        }

        public static OperationCatalog From(params Assembly[] assemblies)
        {
            var catalog = new OperationCatalog();
            foreach (Assembly assembly in assemblies)
            {
                catalog.AddFrom(assembly);
            }
            return catalog;
        }
    }
}
