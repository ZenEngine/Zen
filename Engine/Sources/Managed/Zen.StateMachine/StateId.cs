using System.Text;

namespace Zen.StateMachine;

/// <summary>
/// 状態の安定 ID(Docs/Design/StateMachine.md §3.1)。状態の型の正典名(名前空間 + 入れ子を '.' でつないだ名前)の FNV-1a 32。
/// 宣言の並べ替えや行の追加では変わらない。改名では変わる。Trace・[SimState]・エディタ表示はすべてこの ID で状態を指す。
/// </summary>
public readonly record struct StateId(uint Value)
{
    /// <summary>根(<see cref="Root"/>)の ID。</summary>
    public static readonly StateId RootId = Of(typeof(Root));

    public static StateId Of(Type stateType) => new(Fnv1a32(CanonicalName(stateType)));

    public static StateId Of<T>() => Of(typeof(T));

    /// <summary>正典名(<c>Namespace.Outer.Inner</c>)。</summary>
    public static string CanonicalName(Type type) => (type.FullName ?? type.Name).Replace('+', '.');

    public override string ToString() => Value.ToString("x8");

    internal static uint Fnv1a32(string text)
    {
        uint hash = 2166136261u;
        foreach (byte b in Encoding.UTF8.GetBytes(text))
        {
            hash ^= b;
            hash *= 16777619u;
        }
        return hash;
    }
}

/// <summary>機械の暗黙の根(トップレベルの状態の親)。<c>b.From&lt;Root&gt;()</c> の遷移は、どの状態からでも有効になる。根は退出も再入もしない。</summary>
public sealed class Root
{
    private Root() { }
}
