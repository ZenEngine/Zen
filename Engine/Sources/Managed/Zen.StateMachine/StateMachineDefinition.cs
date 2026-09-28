using System.Text;

namespace Zen.StateMachine;

/// <summary>
/// 状態機械の定義(Docs/Design/StateMachine.md §3・§4.1)。<see cref="Build"/> で状態の木と遷移表を宣言する。
/// 定義は不変で、1 つのインスタンスを多数の個体(<see cref="StateMachine{TOwner}"/>)で共有する:
/// <code>static readonly PlayerMachine Definition = new();</code>
/// 初めて使われたときに 1 回だけ組み立てて検証する(誤りは <see cref="StateMachineDefinitionException"/>)。
/// </summary>
public abstract class StateMachineDefinition<TOwner> where TOwner : class
{
    private CompiledDefinition<TOwner>? _compiled;

    /// <summary>状態の木と遷移表を宣言する。</summary>
    protected abstract void Build(StateMachineBuilder<TOwner> builder);

    /// <summary>定義の名前(診断用。既定は型名)。</summary>
    public virtual string Name => GetType().Name;

    internal CompiledDefinition<TOwner> Compiled
    {
        get
        {
            if (_compiled == null)
            {
                var builder = new StateMachineBuilder<TOwner>(null);
                Build(builder);
                _compiled = CompiledDefinition<TOwner>.Compile(Name, builder);
            }
            return _compiled;
        }
    }

    /// <summary>組み立てと検証だけを行う(テスト・ツール用。誤りがあれば例外)。</summary>
    public void Validate() => _ = Compiled;

    /// <summary>定義を Mermaid の状態図で書き出す(人のレビューと AI エージェントの読み取り用。§12)。</summary>
    public string ToMermaid() => Compiled.ToMermaid();

    /// <summary>状態の型から ID を引く(宣言されていなければ例外)。</summary>
    public StateId IdOf<TState>() => Compiled.Ids[Compiled.IndexOf(typeof(TState))];

    /// <summary>ID から状態の名前を引く(診断用)。</summary>
    public string NameOf(StateId id) => Compiled.NameOf(id);
}

/// <summary>定義の誤り(組み立て時に検出。すべての誤りをまとめて持つ)。</summary>
public sealed class StateMachineDefinitionException : Exception
{
    public StateMachineDefinitionException(string definition, IReadOnlyList<string> errors)
        : base($"状態機械 {definition} の定義に誤りがあります:\n  - " + string.Join("\n  - ", errors))
    {
        Errors = errors;
    }

    public IReadOnlyList<string> Errors { get; }
}

/// <summary>状態の宣言の追加設定。</summary>
public sealed class StateOptions
{
    internal Type? LocalType;
    internal bool IgnoresCompletion;

    /// <summary>この状態のタスクが完了しても、完了を遷移理由として要求しない(受け手が無くても正常。§4.5)。</summary>
    public StateOptions IgnoreCompletion()
    {
        IgnoresCompletion = true;
        return this;
    }

    /// <summary>この状態のローカルデータの型(入場時に既定値へ初期化。<c>s.Local&lt;T&gt;()</c> で読む。§3.2)。</summary>
    public StateOptions WithLocal<TLocal>() where TLocal : struct
    {
        LocalType = typeof(TLocal);
        return this;
    }
}

/// <summary>状態の木と遷移表の宣言(根と、入れ子の機械の本体で共通)。</summary>
public sealed class StateMachineBuilder<TOwner> where TOwner : class
{
    internal sealed class StateDecl
    {
        public required Type Type;
        public required Type? Parent; // null = 根
        public required Func<State<TOwner>> Factory;
        public required StateOptions Options;
        public bool IsMachine;
    }

    internal sealed class TransitionDecl
    {
        public required Type Source;
        public int Order;
        public Type? EventType;
        public bool IsCompletion;
        public Type? CompletedChild; // null = 自分自身の完了
        public Func<TOwner, bool>? Guard;
        public string? GuardLabel;
        public float After;
        public Type? Target;
        public TransitionAction Action;
        public bool Finished;
    }

    internal enum TransitionAction : byte { None, GoTo, Ignore, Complete }

    private readonly Type? _container;
    private readonly Shared _shared;

    internal sealed class Shared
    {
        public readonly List<StateDecl> States = new();
        public readonly List<TransitionDecl> Transitions = new();
        public readonly Dictionary<Type, Type> Initials = new(); // コンテナ(根は typeof(Root))→ 初期の子
        public readonly List<string> Errors = new();
    }

    internal StateMachineBuilder(Type? container, Shared? shared = null)
    {
        _container = container;
        _shared = shared ?? new Shared();
    }

    internal Shared Declarations => _shared;

    /// <summary>子を持たない状態を宣言する。</summary>
    public StateOptions State<TState>() where TState : State<TOwner>, new()
    {
        var options = new StateOptions();
        _shared.States.Add(new StateDecl { Type = typeof(TState), Parent = _container, Factory = static () => new TState(), Options = options });
        return options;
    }

    /// <summary>子の状態を持つ状態(入れ子の機械)を宣言する。<paramref name="body"/> の中で子と初期の子を宣言する。</summary>
    public StateOptions Machine<TState>(Action<StateMachineBuilder<TOwner>> body) where TState : State<TOwner>, new()
    {
        var options = new StateOptions();
        _shared.States.Add(new StateDecl
        {
            Type = typeof(TState), Parent = _container, Factory = static () => new TState(), Options = options, IsMachine = true,
        });
        body(new StateMachineBuilder<TOwner>(typeof(TState), _shared));
        return options;
    }

    /// <summary>この階層の初期の子を宣言する(無ければ最初に宣言した子)。</summary>
    public void Initial<TState>() where TState : State<TOwner>
    {
        Type container = _container ?? typeof(Root);
        if (!_shared.Initials.TryAdd(container, typeof(TState)))
        {
            _shared.Errors.Add($"{Describe(container)} の Initial が 2 回宣言されています");
        }
    }

    /// <summary>遷移元を指定して遷移を宣言する。<typeparamref name="TState"/> に <see cref="Root"/> を渡すと、どの状態からでも有効な遷移になる。</summary>
    public TransitionBuilder<TOwner> From<TState>() where TState : class
    {
        var decl = new TransitionDecl { Source = typeof(TState), Order = _shared.Transitions.Count };
        _shared.Transitions.Add(decl);
        return new TransitionBuilder<TOwner>(decl, _shared.Errors);
    }

    internal static string Describe(Type type) => type == typeof(Root) ? "Root" : type.Name;
}

/// <summary>遷移の宣言(<c>From&lt;A&gt;().On&lt;E&gt;().When(...).To&lt;B&gt;()</c>)。</summary>
public sealed class TransitionBuilder<TOwner> where TOwner : class
{
    private readonly StateMachineBuilder<TOwner>.TransitionDecl _decl;
    private readonly List<string> _errors;

    internal TransitionBuilder(StateMachineBuilder<TOwner>.TransitionDecl decl, List<string> errors)
    {
        _decl = decl;
        _errors = errors;
    }

    private string Where => $"From<{StateMachineBuilder<TOwner>.Describe(_decl.Source)}>() の遷移(宣言 #{_decl.Order})";

    /// <summary>外部イベント <typeparamref name="TEvent"/> で遷移する。</summary>
    public TransitionBuilder<TOwner> On<TEvent>()
    {
        if (_decl.EventType != null || _decl.IsCompletion)
        {
            _errors.Add($"{Where}: きっかけ(On / OnCompleted)は 1 つだけ指定できます");
        }
        _decl.EventType = typeof(TEvent);
        return this;
    }

    /// <summary>この状態(遷移元)の完了で遷移する。</summary>
    public TransitionBuilder<TOwner> OnCompleted()
    {
        if (_decl.EventType != null || _decl.IsCompletion)
        {
            _errors.Add($"{Where}: きっかけ(On / OnCompleted)は 1 つだけ指定できます");
        }
        _decl.IsCompletion = true;
        return this;
    }

    /// <summary>子孫の状態 <typeparamref name="TChild"/> の完了で遷移する(完了は自動では上へ伝わらない。§4.5)。</summary>
    public TransitionBuilder<TOwner> OnCompleted<TChild>() where TChild : class
    {
        OnCompleted();
        _decl.CompletedChild = typeof(TChild);
        return this;
    }

    /// <summary>
    /// ガード(同期・副作用なし・<c>static</c> ラムダ推奨)。選択のその場で評価し、結果を保存しない。
    /// <paramref name="label"/> はエディタ表示・Mermaid の名前(省略時は <c>guard</c>)。
    /// </summary>
    public TransitionBuilder<TOwner> When(Func<TOwner, bool> guard, string? label = null)
    {
        if (_decl.Guard != null)
        {
            _errors.Add($"{Where}: When は 1 つだけ指定できます(条件は 1 つの式にまとめる)");
        }
        _decl.Guard = guard;
        _decl.GuardLabel = label;
        return this;
    }

    /// <summary>遷移元の状態に入ってから <paramref name="seconds"/> 秒(所有者の時計)で遷移する。0 より大きいこと。</summary>
    public TransitionBuilder<TOwner> After(float seconds)
    {
        if (!(seconds > 0.0f))
        {
            _errors.Add($"{Where}: After の秒数は 0 より大きくしてください({seconds})。即時なら When か Request を使います");
        }
        _decl.After = seconds;
        return this;
    }

    /// <summary>遷移先。</summary>
    public void To<TState>() where TState : class => Finish(StateMachineBuilder<TOwner>.TransitionAction.GoTo, typeof(TState));

    /// <summary>イベントを消費する(遷移しない。祖先への探索を止める)。</summary>
    public void Ignore() => Finish(StateMachineBuilder<TOwner>.TransitionAction.Ignore, null);

    /// <summary>遷移元の状態自身の完了を積む(例: <c>OnCompleted&lt;Child&gt;().Complete()</c> で親を完了させる)。</summary>
    public void Complete() => Finish(StateMachineBuilder<TOwner>.TransitionAction.Complete, null);

    private void Finish(StateMachineBuilder<TOwner>.TransitionAction action, Type? target)
    {
        if (_decl.Finished)
        {
            _errors.Add($"{Where}: 遷移先(To / Ignore / Complete)は 1 つだけ指定できます");
        }
        _decl.Finished = true;
        _decl.Action = action;
        _decl.Target = target;
    }
}

internal enum TransitionTriggerKind : byte { Event, Completion, Eventless }

internal sealed class CompiledTransition<TOwner> where TOwner : class
{
    public required int Source;
    public required TransitionTriggerKind Kind;
    public Type? EventType;
    public int CompletedState; // Completion のとき: 完了を受ける状態(自分自身 or 子孫)
    public Func<TOwner, bool>? Guard;
    public string? GuardLabel;
    public double After; // 0 = なし
    public required StateMachineBuilder<TOwner>.TransitionAction Action;
    public int Target = -1;
    public required int Order;
}

/// <summary>組み立て済みの定義(配列形。状態の番号 0 は根)。</summary>
internal sealed class CompiledDefinition<TOwner> where TOwner : class
{
    public required string Name;
    public required Type[] Types;
    public required StateId[] Ids;
    public required int[] Parent;       // 根は -1
    public required int[] Depth;        // 根は 0、トップレベルは 1
    public required int[] InitialChild; // 子が無ければ -1
    public required State<TOwner>?[] States; // 根は null
    public required Type?[] LocalTypes;
    public required bool[] IgnoresCompletion;
    public required bool[] HasUpdate;
    public required bool[] HasEventless;
    public required CompiledTransition<TOwner>[][] Transitions; // 遷移元ごと(宣言順)
    public int MaxDepth;
    private Dictionary<Type, int> _index = new();

    public int Count => Types.Length;

    public int IndexOf(Type type) => _index.TryGetValue(type, out int index)
        ? index
        : throw new InvalidOperationException($"状態 {type.Name} は {Name} に宣言されていません");

    public bool TryIndexOf(Type type, out int index) => _index.TryGetValue(type, out index);

    public string NameOf(StateId id)
    {
        for (int i = 0; i < Ids.Length; i++)
        {
            if (Ids[i] == id)
            {
                return StateMachineBuilder<TOwner>.Describe(Types[i]);
            }
        }
        return id.ToString();
    }

    public string NameOf(int state) => StateMachineBuilder<TOwner>.Describe(Types[state]);

    public bool IsProperDescendant(int state, int ancestor)
    {
        for (int s = Parent[state]; s >= 0; s = Parent[s])
        {
            if (s == ancestor)
            {
                return true;
            }
        }
        return false;
    }

    public int CommonAncestor(int a, int b)
    {
        while (Depth[a] > Depth[b]) { a = Parent[a]; }
        while (Depth[b] > Depth[a]) { b = Parent[b]; }
        while (a != b)
        {
            a = Parent[a];
            b = Parent[b];
        }
        return a;
    }

    public static CompiledDefinition<TOwner> Compile(string name, StateMachineBuilder<TOwner> builder)
    {
        StateMachineBuilder<TOwner>.Shared decl = builder.Declarations;
        var errors = new List<string>(decl.Errors);

        // 状態(根 = 0)。
        var types = new List<Type> { typeof(Root) };
        var index = new Dictionary<Type, int> { [typeof(Root)] = 0 };
        foreach (StateMachineBuilder<TOwner>.StateDecl state in decl.States)
        {
            if (index.ContainsKey(state.Type))
            {
                errors.Add($"状態 {state.Type.Name} が 2 回宣言されています(同じ型は 1 か所にしか置けません)");
                continue;
            }
            index[state.Type] = types.Count;
            types.Add(state.Type);
        }
        int count = types.Count;
        var parent = new int[count];
        var depth = new int[count];
        var initial = new int[count];
        var states = new State<TOwner>?[count];
        var locals = new Type?[count];
        var ignoresCompletion = new bool[count];
        var hasUpdate = new bool[count];
        var hasEventless = new bool[count];
        var ids = new StateId[count];
        var children = new List<int>[count];
        for (int i = 0; i < count; i++)
        {
            children[i] = new List<int>();
            initial[i] = -1;
            ids[i] = StateId.Of(types[i]);
        }
        parent[0] = -1;
        foreach (StateMachineBuilder<TOwner>.StateDecl state in decl.States)
        {
            if (!index.TryGetValue(state.Type, out int i) || types[i] != state.Type || states[i] != null)
            {
                continue;
            }
            parent[i] = state.Parent == null ? 0 : index[state.Parent];
            children[parent[i]].Add(i);
            states[i] = state.Factory();
            locals[i] = state.Options.LocalType;
            ignoresCompletion[i] = state.Options.IgnoresCompletion;
            hasUpdate[i] = OverridesUpdate(state.Type);
            if (state.IsMachine && decl.States.All(s => s.Parent != state.Type))
            {
                errors.Add($"Machine<{state.Type.Name}> に子の状態がありません(子が無いなら State<> で宣言する)");
            }
        }
        for (int i = 1; i < count; i++)
        {
            depth[i] = depth[parent[i]] + 1;
        }
        if (count == 1)
        {
            errors.Add("状態が 1 つも宣言されていません");
        }
        // 初期の子(宣言が無ければ最初の子)。
        for (int i = 0; i < count; i++)
        {
            if (children[i].Count == 0)
            {
                continue;
            }
            initial[i] = children[i][0];
            if (decl.Initials.TryGetValue(types[i], out Type? initialType))
            {
                if (!index.TryGetValue(initialType, out int initialIndex) || parent[initialIndex] != i)
                {
                    errors.Add($"{StateMachineBuilder<TOwner>.Describe(types[i])} の Initial<{initialType.Name}> は直接の子ではありません");
                }
                else
                {
                    initial[i] = initialIndex;
                }
            }
        }
        // StateId の衝突。
        var seenIds = new Dictionary<StateId, Type>();
        for (int i = 0; i < count; i++)
        {
            if (!seenIds.TryAdd(ids[i], types[i]))
            {
                errors.Add($"StateId が衝突しています: {seenIds[ids[i]].FullName} と {types[i].FullName}(どちらかを改名してください)");
            }
        }

        // 遷移。
        var transitions = new List<CompiledTransition<TOwner>>[count];
        for (int i = 0; i < count; i++)
        {
            transitions[i] = new List<CompiledTransition<TOwner>>();
        }
        foreach (StateMachineBuilder<TOwner>.TransitionDecl t in decl.Transitions)
        {
            string where = $"From<{StateMachineBuilder<TOwner>.Describe(t.Source)}>() の遷移(宣言 #{t.Order})";
            if (!index.TryGetValue(t.Source, out int source))
            {
                errors.Add($"{where}: 遷移元 {t.Source.Name} は宣言されていません");
                continue;
            }
            if (!t.Finished)
            {
                errors.Add($"{where}: 遷移先(To / Ignore / Complete)がありません");
                continue;
            }
            TransitionTriggerKind kind = t.EventType != null ? TransitionTriggerKind.Event
                : t.IsCompletion ? TransitionTriggerKind.Completion
                : TransitionTriggerKind.Eventless;
            if (kind == TransitionTriggerKind.Eventless && t.Guard == null && t.After <= 0.0f)
            {
                errors.Add($"{where}: きっかけがありません(On / OnCompleted / When / After のどれかが要ります)");
                continue;
            }
            if (kind != TransitionTriggerKind.Eventless && t.After > 0.0f)
            {
                errors.Add($"{where}: After はイベント・完了のきっかけと併用できません");
            }
            if (kind == TransitionTriggerKind.Eventless && t.Action != StateMachineBuilder<TOwner>.TransitionAction.GoTo)
            {
                errors.Add($"{where}: 条件・時間の遷移は To で遷移先を指定してください(Ignore / Complete は使えません)");
            }
            var compiled = new CompiledTransition<TOwner>
            {
                Source = source, Kind = kind, EventType = t.EventType, Guard = t.Guard, GuardLabel = t.GuardLabel,
                After = t.After, Action = t.Action, Order = t.Order, CompletedState = source,
            };
            if (t.CompletedChild != null)
            {
                if (!index.TryGetValue(t.CompletedChild, out int child) || (child != source && !IsDescendant(parent, child, source)))
                {
                    errors.Add($"{where}: OnCompleted<{t.CompletedChild.Name}> は遷移元の子孫ではありません");
                }
                else
                {
                    compiled.CompletedState = child;
                }
            }
            else if (kind == TransitionTriggerKind.Completion && source == 0)
            {
                errors.Add($"{where}: 根は完了しません(OnCompleted<子>() で子の完了を受けてください)");
            }
            if (t.Action == StateMachineBuilder<TOwner>.TransitionAction.GoTo)
            {
                if (t.Target == null || !index.TryGetValue(t.Target, out int target))
                {
                    errors.Add($"{where}: 遷移先 {t.Target?.Name} は宣言されていません");
                    continue;
                }
                if (target == 0)
                {
                    errors.Add($"{where}: 根へは遷移できません");
                    continue;
                }
                compiled.Target = target;
            }
            if (t.Action == StateMachineBuilder<TOwner>.TransitionAction.Complete && source == 0)
            {
                errors.Add($"{where}: 根は完了できません");
            }
            transitions[source].Add(compiled);
            if (kind == TransitionTriggerKind.Eventless)
            {
                hasEventless[source] = true;
            }
        }
        // 決して選ばれない遷移(同じ遷移元・同じきっかけで、前にガード無しの遷移がある)。
        for (int i = 0; i < count; i++)
        {
            List<CompiledTransition<TOwner>> list = transitions[i];
            for (int later = 0; later < list.Count; later++)
            {
                for (int earlier = 0; earlier < later; earlier++)
                {
                    if (Shadows(list[earlier], list[later]))
                    {
                        errors.Add($"From<{StateMachineBuilder<TOwner>.Describe(types[i])}>() の遷移(宣言 #{list[later].Order})は決して選ばれません"
                            + $"(宣言 #{list[earlier].Order} がガード無しで先に一致します。ガード付きを先に、ガード無しを最後に置いてください)");
                        break;
                    }
                }
            }
        }
        if (errors.Count > 0)
        {
            throw new StateMachineDefinitionException(name, errors);
        }
        int maxDepth = 0;
        for (int i = 0; i < count; i++)
        {
            maxDepth = Math.Max(maxDepth, depth[i]);
        }
        return new CompiledDefinition<TOwner>
        {
            Name = name, Types = types.ToArray(), Ids = ids, Parent = parent, Depth = depth, InitialChild = initial,
            States = states, LocalTypes = locals, IgnoresCompletion = ignoresCompletion, HasUpdate = hasUpdate,
            HasEventless = hasEventless, Transitions = transitions.Select(static l => l.ToArray()).ToArray(),
            MaxDepth = maxDepth, _index = index,
        };
    }

    private static bool IsDescendant(int[] parent, int state, int ancestor)
    {
        for (int s = parent[state]; s >= 0; s = parent[s])
        {
            if (s == ancestor)
            {
                return true;
            }
        }
        return false;
    }

    private static bool Shadows(CompiledTransition<TOwner> earlier, CompiledTransition<TOwner> later)
    {
        if (earlier.Guard != null || earlier.Kind != later.Kind)
        {
            return false;
        }
        return earlier.Kind switch
        {
            TransitionTriggerKind.Event => earlier.EventType == later.EventType,
            TransitionTriggerKind.Completion => earlier.CompletedState == later.CompletedState,
            // 条件・時間: 先の遷移がガード無しで、成立が後の遷移と同時かそれより早い。
            _ => earlier.After <= later.After,
        };
    }

    private static bool OverridesUpdate(Type stateType)
    {
        // 何もしない個体を飛ばす判定(§5.12)。定義の組み立て時に 1 回だけ(毎フレームの経路ではない)。
        var method = stateType.GetMethod(nameof(State<TOwner>.Update), [typeof(StateContext<TOwner>), typeof(float)]);
        return method != null && method.DeclaringType != typeof(State<TOwner>);
    }

    public string ToMermaid()
    {
        var output = new StringBuilder();
        output.Append("stateDiagram-v2\n");
        WriteMermaidChildren(output, 0, 1);
        for (int i = 0; i < Count; i++)
        {
            foreach (CompiledTransition<TOwner> t in Transitions[i])
            {
                string from = i == 0 ? "[*]" : NameOf(i);
                string label = t.Kind switch
                {
                    TransitionTriggerKind.Event => t.EventType!.Name,
                    TransitionTriggerKind.Completion => t.CompletedState == i ? "Completed" : $"Completed({NameOf(t.CompletedState)})",
                    _ => t.After > 0 ? $"After {t.After:0.###}s" : "",
                };
                if (t.Guard != null)
                {
                    label += $" [{t.GuardLabel ?? "guard"}]";
                }
                label = label.Trim();
                string target = t.Action switch
                {
                    StateMachineBuilder<TOwner>.TransitionAction.GoTo => NameOf(t.Target),
                    _ => from,
                };
                string suffix = t.Action switch
                {
                    StateMachineBuilder<TOwner>.TransitionAction.Ignore => " (ignore)",
                    StateMachineBuilder<TOwner>.TransitionAction.Complete => " (complete)",
                    _ => "",
                };
                if (i == 0)
                {
                    // 根の遷移 = どの状態からでも。
                    output.Append("    note right of ").Append(target).Append(" : any ").Append(label).Append(suffix).Append('\n');
                    continue;
                }
                output.Append("    ").Append(from).Append(" --> ").Append(target);
                if (label.Length > 0 || suffix.Length > 0)
                {
                    output.Append(" : ").Append(label).Append(suffix);
                }
                output.Append('\n');
            }
        }
        return output.ToString();
    }

    private void WriteMermaidChildren(StringBuilder output, int container, int indent)
    {
        string pad = new(' ', indent * 4);
        if (InitialChild[container] >= 0)
        {
            output.Append(pad).Append("[*] --> ").Append(NameOf(InitialChild[container])).Append('\n');
        }
        for (int i = 1; i < Count; i++)
        {
            if (Parent[i] != container)
            {
                continue;
            }
            if (InitialChild[i] >= 0)
            {
                output.Append(pad).Append("state ").Append(NameOf(i)).Append(" {\n");
                WriteMermaidChildren(output, i, indent + 1);
                output.Append(pad).Append("}\n");
            }
        }
    }
}
