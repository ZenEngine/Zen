using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Prefab
{
    /// <summary>
    /// ドキュメント(レベル / Prefab)に載る Prefab 拡張ブロブの中身。**マージ結果は入らない** ——
    /// 「どの Prefab をどこに置き、何を上書きしたか」だけ。これが Prefab 更新を伝播できる唯一の理由。
    /// ZTFS v2(<see cref="Core.Serialization.FieldTaggedSerializer"/>・[ZnProperty] オプトイン)で直列化する。
    /// </summary>
    public sealed class PrefabExtensionData
    {
        [ZnProperty]
        public List<PrefabInstanceRecord> Instances { get; set; } = new();
    }

    /// <summary>配置された Prefab インスタンス 1 個(参照 + 疎な差分)。</summary>
    public sealed class PrefabInstanceRecord
    {
        /// <summary>配置先ドキュメントが採番する安定 id(上書きの所属先)。</summary>
        [ZnProperty]
        public ulong InstanceId { get; set; }

        /// <summary>参照する Prefab 資産(<see cref="AssetId"/> の 128bit を 2 つの ulong で持つ)。</summary>
        [ZnProperty]
        public ulong PrefabLow { get; set; }

        [ZnProperty]
        public ulong PrefabHigh { get; set; }

        // 置き場所(AnchorRef の永続形)。Persisted なら親の EntityId、Target なら prefab 内ノードのパス。
        [ZnProperty]
        public ulong ParentEntityId { get; set; }

        [ZnProperty]
        public string ParentTargetPath { get; set; } = string.Empty;

        [ZnProperty]
        public int Index { get; set; }

        /// <summary>値の上書き(葉の単位)。</summary>
        [ZnProperty]
        public List<PropertyOverrideRecord> Properties { get; set; } = new();

        /// <summary>インスタンス側で足したコンポーネント。</summary>
        [ZnProperty]
        public List<AddedComponentRecord> AddedComponents { get; set; } = new();

        /// <summary>インスタンス側で消したコンポーネント(テンプレートには在る)。</summary>
        [ZnProperty]
        public List<TargetPathRecord> RemovedComponents { get; set; } = new();

        /// <summary>インスタンス側で足したエンティティ(部分木ごと)。</summary>
        [ZnProperty]
        public List<AddedEntityRecord> AddedEntities { get; set; } = new();

        /// <summary>インスタンス側で消したエンティティ(テンプレートには在る)。</summary>
        [ZnProperty]
        public List<TargetPathRecord> RemovedEntities { get; set; } = new();

        /// <summary>
        /// 参照する Prefab の AssetRef 形(<see cref="PrefabLow"/>/<see cref="PrefabHigh"/> の鏡)。
        /// 逆参照索引(<see cref="AssetReferenceScanner"/>)は wire 種別 AssetRef しか参照と見なさないため、
        /// ここを [ZnProperty] にして拡張ブロブ内でも「レベル → Prefab」参照が索引に載るようにする
        /// (真実は Low/High のまま。旧ファイルはこのフィールドが無いだけで、再保存時に付く)。
        /// </summary>
        [ZnProperty]
        public AssetId Prefab
        {
            get => new(PrefabLow, PrefabHigh);
            set { PrefabLow = value.Low; PrefabHigh = value.High; }
        }

        public AnchorRef Parent => string.IsNullOrEmpty(ParentTargetPath)
            ? AnchorRef.ForPersisted(ParentEntityId)
            : AnchorRef.ForTarget(new TargetRef(ParentTargetPath));
    }

    /// <summary><see cref="TargetRef"/> の永続形(パス + コンポーネント local id)。</summary>
    public sealed class TargetPathRecord
    {
        [ZnProperty]
        public string Path { get; set; } = string.Empty;

        [ZnProperty]
        public ulong ComponentLocalId { get; set; }

        public TargetRef ToTarget() => new(Path, ComponentLocalId);

        public static TargetPathRecord From(TargetRef target) =>
            new() { Path = target.Path, ComponentLocalId = target.ComponentLocalId };
    }

    /// <summary>
    /// 1 フィールド(葉)の上書き。値は <see cref="Reflection.PropertyValueJson"/> の JSON。
    /// 型は宛先フィールドのスキーマから決まるので、値そのものに型情報を持たせない。
    /// </summary>
    public sealed class PropertyOverrideRecord
    {
        /// <summary>宛先エンティティのパス(<see cref="TargetRef.Path"/>)。</summary>
        [ZnProperty]
        public string Path { get; set; } = string.Empty;

        /// <summary>宛先コンポーネントの prefab-local id。</summary>
        [ZnProperty]
        public ulong ComponentLocalId { get; set; }

        /// <summary>コンポーネント内のフィールドパス(例: <c>_translation._x</c> / <c>_overrideMaterials[0]</c>)。</summary>
        [ZnProperty]
        public string Field { get; set; } = string.Empty;

        [ZnProperty]
        public string ValueJson { get; set; } = string.Empty;

        public TargetRef Target => new(Path, ComponentLocalId);
    }

    /// <summary>インスタンス側で追加されたコンポーネント(宛先エンティティ + コンポーネントの永続形)。</summary>
    public sealed class AddedComponentRecord
    {
        /// <summary>追加先エンティティのパス。</summary>
        [ZnProperty]
        public string Path { get; set; } = string.Empty;

        [ZnProperty]
        public ComponentRecord Component { get; set; } = new();
    }

    /// <summary>インスタンス側で追加されたエンティティ(親 + 部分木)。</summary>
    public sealed class AddedEntityRecord
    {
        /// <summary>親が prefab 内のノードなら、そのパス。空ならインスタンスのルート直下。</summary>
        [ZnProperty]
        public string ParentPath { get; set; } = string.Empty;

        [ZnProperty]
        public int Index { get; set; }

        [ZnProperty]
        public EntityRecord Entity { get; set; } = new();
    }
}
