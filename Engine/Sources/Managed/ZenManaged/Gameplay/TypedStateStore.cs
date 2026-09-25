namespace ZenManaged;

/// <summary>
/// 型ごとに 1 個の状態オブジェクトを持つ入れ物(<see cref="Participant.GetState{T}"/> / <see cref="GameSession.GetState{T}"/>)。
/// ゲームアセンブリの型も置けるが、ホットリロードでは <see cref="DropCollectible"/> で捨てる(旧アセンブリを掴まないため)。
/// </summary>
internal sealed class TypedStateStore
{
    private readonly Dictionary<Type, object> _state = new();

    public T Get<T>() where T : class, new()
    {
        if (_state.TryGetValue(typeof(T), out object? existing))
        {
            return (T)existing;
        }
        var created = new T();
        _state[typeof(T)] = created;
        return created;
    }

    public bool TryGet<T>(out T? state) where T : class
    {
        if (_state.TryGetValue(typeof(T), out object? existing))
        {
            state = (T)existing;
            return true;
        }
        state = null;
        return false;
    }

    /// <summary>ホットリロード前: 回収対象アセンブリの型の状態を捨てる。</summary>
    public void DropCollectible()
    {
        List<Type>? drop = null;
        foreach (Type type in _state.Keys)
        {
            if (type.Assembly.IsCollectible)
            {
                (drop ??= new()).Add(type);
            }
        }
        if (drop == null)
        {
            return;
        }
        foreach (Type type in drop)
        {
            _state.Remove(type);
        }
    }
}
