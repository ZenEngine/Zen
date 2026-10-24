using System;

namespace ZenEditor.Reflection.Entities
{
    /// <summary>
    /// コンポーネント実体(<see cref="ComponentInstance"/>)の安定 ID。世界(レベル)内で一意・永続(将来)。
    /// 参照等価や配列 index ではなくこれで同定し、Runtime replica と対応付ける。<c>0 = None</c>。
    /// 採番権は編集モデル(EntityDocument)側。上位ビットは Runtime 発生(Play 中 spawn 等)用に予約する。
    /// </summary>
    public readonly record struct ComponentId(ulong Value) : IComparable<ComponentId>
    {
        public static readonly ComponentId None = default;

        /// <summary>Runtime 発生 ID のレンジ開始(最上位ビット)。Editor 採番はこれ未満。</summary>
        public const ulong RuntimeRangeStart = 1UL << 63;

        /// <summary>
        /// 派生個体(Prefab の中身など、保存されずセッションごとに作り直されるもの)のセッション id のレンジ開始。
        /// 永続の採番(保存される id)はこれ未満。番号空間を分けるのは、保存される**採番上限**を、保存されない
        /// 派生個体の採番が押し上げないようにするため(<c>Docs/Design/EntityReference.md</c> P1 / U4)。
        /// </summary>
        public const ulong DerivedRangeStart = 1UL << 61;

        public bool IsValid => Value != 0;

        /// <summary>派生個体のセッション id か(保存されない。セッションを跨いで安定しない)。</summary>
        public bool IsDerivedSession => !IsRuntimeSpawned && (Value & DerivedRangeStart) != 0;

        /// <summary>Runtime が Play 中に発生させた(編集モデルには永続しない)ID か。</summary>
        public bool IsRuntimeSpawned => (Value & RuntimeRangeStart) != 0;

        public int CompareTo(ComponentId other) => Value.CompareTo(other.Value);

        public override string ToString() => IsValid ? $"C{Value:x}" : "C:None";
    }
}
