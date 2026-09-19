namespace ZenManaged;

/// <summary>
/// コンポーネント個体を指す**実行時ハンドル**(エンティティ + 型 ID)。
///
/// **保存してはならない** — <see cref="ZenManaged.Entity"/> が versioned なハンドル(C++ の
/// <c>EntityHandle</c> = index+version)なので、この値もセッション内でのみ意味を持ち、
/// エンティティが破棄されれば stale 化する。永続する参照が必要な場合は authoring 側の id を使う。
///
/// 1 エンティティ 1 型の不変条件(wire / FindComponentByType / prefab のマージが、いずれも型名キーの
/// upsert で成り立っている土台)の下で、この組はコンポーネント個体を一意に識別する。
/// native ラッパーの同一性はこの値等価(参照ではない —— GetComponent は都度新インスタンスを返す)。
/// </summary>
public readonly struct ComponentHandle : IEquatable<ComponentHandle>
{
    public Entity Entity { get; }

    /// <summary>型 ID(native = C++ TypeInfo::GetTypeId、managed = 型名 FNV-1a32)。</summary>
    public uint TypeId { get; }

    public ComponentHandle(Entity entity, uint typeId)
    {
        Entity = entity;
        TypeId = typeId;
    }

    public bool Equals(ComponentHandle other) => Entity.Equals(other.Entity) && TypeId == other.TypeId;
    public override bool Equals(object? obj) => obj is ComponentHandle other && Equals(other);
    public override int GetHashCode() => HashCode.Combine(Entity, TypeId);
    public static bool operator ==(ComponentHandle a, ComponentHandle b) => a.Equals(b);
    public static bool operator !=(ComponentHandle a, ComponentHandle b) => !a.Equals(b);
    public override string ToString() => $"Component({Entity.Id:x}:{TypeId:x8})";
}
