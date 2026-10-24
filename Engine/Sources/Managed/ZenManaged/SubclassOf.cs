using System.Text.Json;

namespace ZenManaged;

/// <summary>
/// このクラスとその派生を**型参照(<see cref="SubclassOf{T}"/>)の候補**として登録する(Docs/Design/ScriptData.md §2)。
/// 階層の根に 1 回だけ付ける(派生には付けない=継承で決まる)。付けた根と public・非ネストの派生はすべて
/// スクリプト型 schema に載り(エディタの型の選択欄の候補)、ランタイムでは名前から型を引ける。
/// <see cref="Component"/> の階層(と ScriptData の階層)は付けなくても候補になる。
/// </summary>
[AttributeUsage(AttributeTargets.Class, Inherited = false)]
public sealed class SubclassRootAttribute : Attribute
{
}

/// <summary>
/// 型への参照(<typeparamref name="T"/> の派生だけを指す。Docs/Design/ScriptData.md §2)。<c>[ZnProperty]</c> で保存でき、
/// 保存値は型の正典名(C# = 完全名 / C++ = ZNCLASS の型名)の文字列。空 = 未指定。
/// 解決(<see cref="Resolve"/>)は登録済みのスクリプト型の表から引き、T の派生でなければ null。
/// </summary>
public readonly struct SubclassOf<T> : IEquatable<SubclassOf<T>> where T : class
{
    public SubclassOf(string? typeName) => TypeName = string.IsNullOrEmpty(typeName) ? null : typeName;

    /// <summary>保存されている型名(null = 未指定)。旧名のまま保存されていることもある(解決は旧名も試す)。</summary>
    public string? TypeName { get; }

    public bool IsEmpty => TypeName == null;

    /// <summary>型から作る(<typeparamref name="TSub"/> の正典名を保存する)。</summary>
    public static SubclassOf<T> Of<TSub>() where TSub : T => new(ScriptTypes.CanonicalNameOf(typeof(TSub)));

    /// <summary>型を引く(未指定・見つからない・T の派生でない = null)。</summary>
    public Type? Resolve()
        => ScriptTypes.Resolve(TypeName) is { } entry && typeof(T).IsAssignableFrom(entry.Type) ? entry.Type : null;

    /// <summary>既定構築したインスタンスを作る(解決できない・作れない型 = null)。</summary>
    public T? CreateInstance()
        => ScriptTypes.Resolve(TypeName) is { Create: { } create } entry && typeof(T).IsAssignableFrom(entry.Type)
            ? create() as T
            : null;

    public bool Equals(SubclassOf<T> other) => string.Equals(TypeName, other.TypeName, StringComparison.Ordinal);
    public override bool Equals(object? obj) => obj is SubclassOf<T> other && Equals(other);
    public override int GetHashCode() => TypeName?.GetHashCode(StringComparison.Ordinal) ?? 0;
    public override string ToString() => TypeName ?? "None";
}

/// <summary>
/// スクリプト型 1 個の登録(型参照の解決用。生成コードが正、reflection はフォールバック)。
/// コンポーネントは生成/適用を <see cref="ComponentDescriptor"/> が持つので、ここは名前 → 型の対応だけを載せる。
/// </summary>
public sealed class ScriptTypeEntry
{
    /// <summary>正典名(完全名)。</summary>
    public required string TypeName { get; init; }

    public required Type Type { get; init; }

    /// <summary>既定構築(null = 作れない: 抽象・既定コンストラクタなし・コンポーネント)。</summary>
    public Func<object>? Create { get; init; }

    /// <summary>
    /// ZTFS bag(TaggedBinary.Parse の結果)を [ZnProperty] メンバへ適用する(ScriptData のインスタンス化。null = 値を持たない型)。
    /// 変換意味論はスクリプトコンポーネントの適用と同じ(生成コードが正)。
    /// </summary>
    public Action<object, Dictionary<string, object?>>? Apply { get; init; }

    /// <summary>schema record を書く(null = 書かない: コンポーネントは記述子が書く)。</summary>
    public Action<Utf8JsonWriter>? WriteSchemaRecord { get; init; }

    /// <summary>この型が参照する enum / ユーザー struct / 中間の基底の record(完全名, writer)。</summary>
    public IReadOnlyList<KeyValuePair<string, Action<Utf8JsonWriter>>> SchemaReferencedTypes { get; init; } = [];

    /// <summary>[FormerName] の旧名。</summary>
    public IReadOnlyList<string> FormerNames { get; init; } = [];
}

/// <summary>
/// 登録済みスクリプト型の表(組み込み = ZenManaged / ゲーム = Game.dll。ゲームはリロードで入れ替わる)。
/// ゲームスレッド専用。
/// </summary>
internal static class ScriptTypes
{
    private static readonly Dictionary<string, ScriptTypeEntry> _builtin = new(StringComparer.Ordinal);
    private static readonly Dictionary<string, ScriptTypeEntry> _game = new(StringComparer.Ordinal);

    internal static void RegisterBuiltin(IEnumerable<ScriptTypeEntry> entries)
    {
        foreach (ScriptTypeEntry entry in entries)
        {
            _builtin[entry.TypeName] = entry;
        }
    }

    internal static void SetGame(IEnumerable<ScriptTypeEntry> entries)
    {
        _game.Clear();
        foreach (ScriptTypeEntry entry in entries)
        {
            _game[entry.TypeName] = entry;
        }
    }

    /// <summary>ゲームの型を手放す(アンロード前。旧アセンブリの型を掴まない)。</summary>
    internal static void ClearGame() => _game.Clear();

    internal static IEnumerable<ScriptTypeEntry> All() => _builtin.Values.Concat(_game.Values);

    /// <summary>名前から引く(ゲーム → 組み込み → 旧名。見つからなければ null)。</summary>
    internal static ScriptTypeEntry? Resolve(string? typeName)
    {
        if (string.IsNullOrEmpty(typeName))
        {
            return null;
        }
        if (_game.TryGetValue(typeName, out ScriptTypeEntry? game))
        {
            return game;
        }
        if (_builtin.TryGetValue(typeName, out ScriptTypeEntry? builtin))
        {
            return builtin;
        }
        foreach (ScriptTypeEntry entry in All())
        {
            if (entry.FormerNames.Contains(typeName, StringComparer.Ordinal))
            {
                return entry;
            }
        }
        return null;
    }

    /// <summary>型の正典名(native の生成ラッパー = C++ の型名 / スクリプト = 完全名)。</summary>
    internal static string CanonicalNameOf(Type type)
        => type.GetCustomAttributes(typeof(GeneratedNativeComponentAttribute), false).Length > 0
            ? type.Name
            : type.FullName!;
}
