namespace ZenManaged;

/// <summary>
/// コンポーネント個体の識別子。
///
/// **Phase 1(現在)**: native 側にコンポーネント個体 ID がまだ無いため、(EntityId, TypeId) の
/// 合成値。1 エンティティ 1 型の現行制約下では個体を一意に識別できる。
/// **Phase 2(Multiplicity 導入時)**: native の世代付き個体 ID に置き換える(この型の形は変えない
/// 前提で API を先に固定しておく)。
/// </summary>
public readonly struct ComponentId : IEquatable<ComponentId>
{
    public ulong EntityId { get; }

    /// <summary>型 ID(native = C++ TypeInfo::GetTypeId、managed = 型名 FNV-1a32)。</summary>
    public uint TypeId { get; }

    public ComponentId(ulong entityId, uint typeId)
    {
        EntityId = entityId;
        TypeId = typeId;
    }

    public bool Equals(ComponentId other) => EntityId == other.EntityId && TypeId == other.TypeId;
    public override bool Equals(object? obj) => obj is ComponentId other && Equals(other);
    public override int GetHashCode() => HashCode.Combine(EntityId, TypeId);
    public static bool operator ==(ComponentId a, ComponentId b) => a.Equals(b);
    public static bool operator !=(ComponentId a, ComponentId b) => !a.Equals(b);
    public override string ToString() => $"Component({EntityId:x}:{TypeId:x8})";
}
