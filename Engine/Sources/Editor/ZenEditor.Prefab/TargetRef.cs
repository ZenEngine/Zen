using System;
using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Prefab
{
    /// <summary>
    /// Prefab インスタンスの中のサブオブジェクトを指す**唯一のキー**。
    ///
    /// <para>
    /// <see cref="Path"/> = prefab-local id の連鎖(ネストされた prefab インスタンスの local id を辿り、
    /// 最後に対象エンティティの local id で終わる)。例: 外側 prefab の entity 3 → <c>"3"</c> /
    /// 外側にネストされた prefab インスタンス 7 の中の entity 2 → <c>"7/2"</c>。
    /// </para>
    ///
    /// <para>
    /// **EntityId では指さない**。派生エンティティの EntityId はセッションローカル(保存しない)なので、
    /// 上書きの宛先にならない。名前やインデックスでも指さない —— テンプレート側の改名/並べ替えで迷子になる。
    /// パス以外の指し方を作らないこと。
    /// </para>
    /// </summary>
    public readonly record struct TargetRef(string Path, ulong ComponentLocalId = 0)
    {
        public bool IsValid => !string.IsNullOrEmpty(Path);

        /// <summary>この entity のパスへ、ネストされた prefab の中の local id を継ぎ足す。</summary>
        public TargetRef Descend(ulong localId) =>
            new(string.IsNullOrEmpty(Path) ? localId.ToString() : $"{Path}/{localId}");

        /// <summary>同じ entity のコンポーネント(prefab-local な ComponentId)を指す。</summary>
        public TargetRef Component(ulong componentLocalId) => this with { ComponentLocalId = componentLocalId };

        /// <summary>コンポーネント指定を外して所有 entity を指す。</summary>
        public TargetRef Owner() => this with { ComponentLocalId = 0 };

        public static TargetRef Entity(ulong localId) => new(localId.ToString());

        public override string ToString() => ComponentLocalId == 0 ? Path : $"{Path}#{ComponentLocalId}";
    }

    /// <summary>インスタンスや追加エンティティの**置き場所**。3 通りしかない。</summary>
    public enum AnchorKind
    {
        /// <summary>ドキュメントのルート直下。</summary>
        Root,

        /// <summary>永続エンティティ(ドキュメントが保存している普通のエンティティ)の下。</summary>
        Persisted,

        /// <summary>派生エンティティ(prefab の中のノード)の下。</summary>
        Target,
    }

    /// <summary>
    /// 親の指し方。永続エンティティは EntityId で、prefab の中のノードは <see cref="TargetRef"/> で指す
    /// (派生 id は保存しないので EntityId では指せない)。**不正な組み合わせを作れないよう factory 経由**。
    /// </summary>
    public readonly record struct AnchorRef
    {
        private AnchorRef(AnchorKind kind, ulong persistedEntityId, TargetRef target)
        {
            Kind = kind;
            PersistedEntityId = persistedEntityId;
            Target = target;
        }

        public AnchorKind Kind { get; }

        /// <summary><see cref="AnchorKind.Persisted"/> のときのみ有効(≠ 0)。</summary>
        public ulong PersistedEntityId { get; }

        /// <summary><see cref="AnchorKind.Target"/> のときのみ有効。</summary>
        public TargetRef Target { get; }

        public static AnchorRef Root() => new(AnchorKind.Root, 0, default);

        public static AnchorRef ForPersisted(ulong entityId) => entityId == 0
            ? Root()
            : new AnchorRef(AnchorKind.Persisted, entityId, default);

        public static AnchorRef ForTarget(TargetRef target) => target.IsValid
            ? new AnchorRef(AnchorKind.Target, 0, target)
            : throw new ArgumentException("AnchorRef.ForTarget requires a valid TargetRef.", nameof(target));

        /// <summary>読込時の検証(壊れたデータは Root へ縮退させる側で使う)。</summary>
        public bool IsValid => Kind switch
        {
            AnchorKind.Root => PersistedEntityId == 0 && !Target.IsValid,
            AnchorKind.Persisted => PersistedEntityId != 0 && !Target.IsValid,
            AnchorKind.Target => PersistedEntityId == 0 && Target.IsValid,
            _ => false,
        };
    }

    /// <summary>
    /// 派生エンティティ/コンポーネントに付ける所有者マーカ(Core の <c>DerivedFrom</c> に入る不透明な値)。
    /// 「どのインスタンスの、テンプレート内のどのノードか」= 再マージのときの**同一性の基準**。
    /// </summary>
    public sealed class PrefabLink
    {
        public PrefabLink(ulong instanceId, TargetRef target)
        {
            InstanceId = instanceId;
            Target = target;
        }

        public ulong InstanceId { get; }

        public TargetRef Target { get; }
    }
}
