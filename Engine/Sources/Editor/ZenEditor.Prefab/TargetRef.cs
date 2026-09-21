using System;
using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Prefab
{
    /// <summary>
    /// Prefab インスタンスの中のサブオブジェクトを指す**唯一のキー**。個体の指し方は
    /// <see cref="ZenEditor.Reflection.SceneObjectRef"/> と同じ = **その個体を定義したドキュメントのスコープ + そこでの id**。
    ///
    /// <para>
    /// Entity: <see cref="Path"/> = ネストされた prefab インスタンスの id を辿り、最後に対象エンティティの id で終わる。
    /// 例: 外側 prefab の entity 3 → <c>"3"</c> / 外側にネストされた prefab インスタンス 7 の中の entity 2 → <c>"7/2"</c>。
    /// </para>
    ///
    /// <para>
    /// コンポーネント: <see cref="Path"/> = **そのコンポーネントを定義した prefab までのインスタンス id の連鎖**(Entity の id は
    /// 含まない。外側 prefab 自身が定義したものは空)+ <see cref="ComponentLocalId"/>。所有 Entity にぶら下げない ——
    /// 内側の Entity に外側の prefab が足したコンポーネントは外側のスコープで、テンプレート由来のものと同じ番号でも衝突しない。
    /// 所有 Entity は実体化した結果(<c>PrefabLink</c> を持つ木)から引く。
    /// </para>
    ///
    /// <para>
    /// 記録(上書き・削除・追加先)に書くパスは **そのインスタンスの中身からの相対**(インスタンス自身の id は含まない)。
    /// 実体化のときに、そのインスタンスの中身の接頭辞を継ぎ足して解決する。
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
        public bool IsValid => !string.IsNullOrEmpty(Path) || ComponentLocalId != 0;

        public bool IsComponent => ComponentLocalId != 0;

        /// <summary>このパス(prefab のスコープ)へ、その中の local id(ネストのインスタンス / Entity)を継ぎ足す。</summary>
        public TargetRef Descend(ulong localId) =>
            new(string.IsNullOrEmpty(Path) ? localId.ToString() : $"{Path}/{localId}");

        /// <summary>このパスを**スコープ**として、そのスコープの prefab が定義したコンポーネントを指す。</summary>
        public TargetRef DefinedComponent(ulong componentLocalId) => new(Path ?? string.Empty, componentLocalId);

        /// <summary><paramref name="prefix"/>(インスタンスの中身の接頭辞)を継ぎ足す(記録の相対パス → 実体化の中のキー)。</summary>
        public TargetRef Under(TargetRef prefix) =>
            string.IsNullOrEmpty(prefix.Path) ? this
            : string.IsNullOrEmpty(Path) ? new TargetRef(prefix.Path, ComponentLocalId)
            : new TargetRef($"{prefix.Path}/{Path}", ComponentLocalId);

        /// <summary><see cref="Under"/> の逆(接頭辞の外を指していれば null)。</summary>
        public TargetRef? RelativeTo(TargetRef prefix)
        {
            if (string.IsNullOrEmpty(prefix.Path))
            {
                return this;
            }
            string path = Path ?? string.Empty;
            if (path == prefix.Path)
            {
                return new TargetRef(string.Empty, ComponentLocalId);
            }
            return path.StartsWith(prefix.Path + "/", StringComparison.Ordinal)
                ? new TargetRef(path[(prefix.Path.Length + 1)..], ComponentLocalId)
                : null;
        }

        public static TargetRef Entity(ulong localId) => new(localId.ToString());

        public override string ToString() =>
            ComponentLocalId == 0 ? Path
            : string.IsNullOrEmpty(Path) ? $"#{ComponentLocalId}"
            : $"{Path}/#{ComponentLocalId}";
    }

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
    public sealed class PrefabLink : ZenEditor.Reflection.Entities.IDerivedIdentity
    {
        public PrefabLink(ulong instanceId, TargetRef target)
        {
            InstanceId = instanceId;
            Target = target;
        }

        public ulong InstanceId { get; }

        public TargetRef Target { get; }

        // オブジェクト参照の identity(EntityReference.md §3)。エディタのセッションは最外インスタンスを Target に含めない
        // (InstanceId が持つ)ので先頭に足す。cook は Target に全段が入っている(InstanceId = 0)。
        string ZenEditor.Reflection.Entities.IDerivedIdentity.IdentityEntityPath =>
            InstanceId != 0 ? $"{InstanceId}/{Target.Path}" : Target.Path;

        ulong ZenEditor.Reflection.Entities.IDerivedIdentity.IdentityComponentId => Target.ComponentLocalId;

        // コンポーネントのスコープ = それを定義した prefab までの連鎖(Target.Path。Entity の id は含まない)。
        string ZenEditor.Reflection.Entities.IDerivedIdentity.IdentityComponentScope =>
            !Target.IsComponent ? string.Empty
            : InstanceId == 0 ? Target.Path ?? string.Empty
            : string.IsNullOrEmpty(Target.Path) ? InstanceId.ToString()
            : $"{InstanceId}/{Target.Path}";
    }
}
