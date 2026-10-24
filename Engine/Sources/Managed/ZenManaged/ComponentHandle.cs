namespace ZenManaged;

/// <summary>
/// コンポーネント個体を指す**実行時ハンドル**(エンティティ + 個体の serial)。C++ の <c>ComponentHandle</c> と同じ。
///
/// **保存してはならない** — <see cref="ZenManaged.Entity"/> が versioned なハンドル(C++ の
/// <c>EntityHandle</c> = index+version)なので、この値もセッション内でのみ意味を持ち、
/// エンティティが破棄されれば stale 化する。永続する参照が必要な場合は authoring 側の id を使う。
///
/// 個体は serial で識別する(型ではない)= 同じ Entity に同じ型のコンポーネントが複数あっても別のハンドルになる。
/// native は C++ の <c>ComponentHandle::serial</c>、managed スクリプトはアンカー(<c>ScriptComponent</c>)の serial。
/// native ラッパーの同一性はこの値等価(参照ではない —— GetComponent は都度新インスタンスを返す)。
/// </summary>
public readonly struct ComponentHandle : IEquatable<ComponentHandle>
{
    public Entity Entity { get; }

    /// <summary>個体の serial(0 = 個体を特定していない)。</summary>
    public ulong Serial { get; }

    public ComponentHandle(Entity entity, ulong serial)
    {
        Entity = entity;
        Serial = serial;
    }

    public bool IsValid => Serial != 0;

    public bool Equals(ComponentHandle other) => Entity.Equals(other.Entity) && Serial == other.Serial;
    public override bool Equals(object? obj) => obj is ComponentHandle other && Equals(other);
    public override int GetHashCode() => HashCode.Combine(Entity, Serial);
    public static bool operator ==(ComponentHandle a, ComponentHandle b) => a.Equals(b);
    public static bool operator !=(ComponentHandle a, ComponentHandle b) => !a.Equals(b);
    public override string ToString() => $"Component({Entity.Id:x}:{Serial:x})";
}
