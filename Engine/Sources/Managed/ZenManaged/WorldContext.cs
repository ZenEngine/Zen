namespace ZenManaged;

/// <summary>
/// どの World に対する操作かを示す値(C++ World::RuntimeId。プロセス内で一意・壊れた World の番号は使い回さない)。
/// World を最初に受ける API(<see cref="DebugDraw"/> など)へ渡す。ゲーム / PIE / 編集 / プレビュー / サムネイルの World を
/// 取り違えないための引数で、暗黙の「今の World」に頼らない。
/// <para>Entity・Component からはそのまま渡せる(居る World になる)。Entity に紐づかない所(GameRules など)は
/// <see cref="Active"/>。保存しない(番号は実行のたびに変わる)。</para>
/// </summary>
public readonly struct WorldContext : IEquatable<WorldContext>
{
    internal ulong Id { get; }

    internal WorldContext(ulong id) => Id = id;

    /// <summary>World を指しているか(0 = 指していない。壊れた World を指す値も操作側で失敗する)。</summary>
    public bool IsValid => Id != 0;

    /// <summary>スクリプトが今動いている World(編集中は編集の World、Play 中は Play の World)。</summary>
    public static unsafe WorldContext Active => new(Native.Api.GetActiveWorld != null ? Native.Api.GetActiveWorld() : 0);

    /// <summary>entity が居る World(居なければ無効な値)。</summary>
    public static unsafe WorldContext Of(Entity entity)
        => new(entity.IsValid && Native.Api.GetEntityWorld != null ? Native.Api.GetEntityWorld(entity.Id) : 0);

    /// <summary>component の持ち主の Entity が居る World。</summary>
    public static WorldContext Of(Component component) => Of(component.Entity);

    public static implicit operator WorldContext(Entity entity) => Of(entity);

    public static implicit operator WorldContext(Component component) => Of(component);

    public bool Equals(WorldContext other) => Id == other.Id;

    public override bool Equals(object? obj) => obj is WorldContext other && Equals(other);

    public override int GetHashCode() => Id.GetHashCode();

    public static bool operator ==(WorldContext a, WorldContext b) => a.Id == b.Id;

    public static bool operator !=(WorldContext a, WorldContext b) => a.Id != b.Id;

    public override string ToString() => $"World#{Id}";
}
