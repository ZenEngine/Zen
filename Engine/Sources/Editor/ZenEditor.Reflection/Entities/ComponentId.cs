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

        public bool IsValid => Value != 0;

        /// <summary>Runtime が Play 中に発生させた(編集モデルには永続しない)ID か。</summary>
        public bool IsRuntimeSpawned => (Value & RuntimeRangeStart) != 0;

        public int CompareTo(ComponentId other) => Value.CompareTo(other.Value);

        public override string ToString() => IsValid ? $"C{Value:x}" : "C:None";
    }
}
