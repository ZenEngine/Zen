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
        /// <summary>現行の形式番号(<see cref="FormatVersion"/>)。</summary>
        public const int CurrentFormatVersion = 1;

        /// <summary>
        /// 記録の形式番号。0 = 旧形式(このフィールドが無い): コンポーネント宛の <c>Path</c> が**所有 Entity のパス**だった。
        /// 1 = コンポーネント宛の <c>Path</c> は**定義元のスコープ**(<see cref="TargetRef"/>)。旧形式は読み込みのときに 1 回だけ
        /// 現行形へ揃える(<see cref="PrefabLevelExtension"/>。旧形式の宛先はテンプレート由来のコンポーネントしか指せなかった =
        /// 定義元は所有 Entity と同じ prefab と証明できるので、推測なしに変換できる)。解決の経路は現行形の 1 本だけ。
        /// 既定値は 0(フィールドの無い旧ブロブを旧形式として読むため)。書くときは必ず現行値を入れる。
        /// </summary>
        [ZnProperty]
        public int FormatVersion { get; set; }

        [ZnProperty]
        public List<PrefabInstanceRecord> Instances { get; set; } = new();

        /// <summary>
        /// これまでに採番した <see cref="PrefabInstanceRecord.InstanceId"/> の最大値(採番上限)。インスタンスを削除しても
        /// 同じ番号を次のインスタンスへ割り当てない — InstanceId はオブジェクト参照の連鎖の段であり、上書きの所属先でも
        /// あるので、再利用すると「消したインスタンスの中」を指していた参照が新しいインスタンスの中を黙って指す。
        /// 0 = 旧データ(現存する最大から再開)。
        /// </summary>
        [ZnProperty]
        public ulong InstanceIdHighWater { get; set; }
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

        /// <summary>
        /// 配置ルートのアウトライナーのフォルダ(<see cref="Core.Assets.Entity.FolderPath"/>)。派生個体はレベル側に保存されない
        /// ので、配置の置き場所の一部としてここで持つ。旧ファイルは省略 = フォルダ無し。
        /// </summary>
        [ZnProperty]
        public string FolderPath { get; set; } = string.Empty;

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
        /// 派生個体のアウトライナーのフォルダ(所属 / 子の空フォルダ)のうち、テンプレートと違うもの(Docs/Design/OutlinerFolders.md §2)。
        /// 項目ごとに上書きの有無を持つ = 変えていない項目にはテンプレートの更新が届く。旧ファイルは省略 = 上書き無し。
        /// </summary>
        [ZnProperty]
        public List<EntityFolderOverrideRecord> EntityFolders { get; set; } = new();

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

    /// <summary>
    /// <see cref="TargetRef"/> の永続形(パス + コンポーネント local id)。パスはインスタンスの中身からの相対。
    /// コンポーネント宛(<see cref="ComponentLocalId"/> ≠ 0)のパスは定義元のスコープ(Entity の id を含まない)。
    /// </summary>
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
        /// <summary>
        /// 宛先コンポーネントを**定義した prefab** までのパス(<see cref="TargetRef.Path"/>。インスタンスの中身からの相対。
        /// インスタンスの prefab 自身が定義したコンポーネントは空)。所有 Entity のパスではない。
        /// </summary>
        [ZnProperty]
        public string Path { get; set; } = string.Empty;

        /// <summary>宛先コンポーネントの、定義元での id。</summary>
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

    /// <summary>派生個体 1 つのフォルダの上書き(項目ごと)。</summary>
    public sealed class EntityFolderOverrideRecord
    {
        /// <summary>宛先の派生個体(インスタンスの中身からの相対パス = <see cref="TargetRef.Path"/>)。</summary>
        [ZnProperty]
        public string Path { get; set; } = string.Empty;

        /// <summary><see cref="FolderPath"/> を上書きしているか(配置ルートの所属は <see cref="PrefabInstanceRecord.FolderPath"/> が持つ)。</summary>
        [ZnProperty]
        public bool HasFolderPath { get; set; }

        [ZnProperty]
        public string FolderPath { get; set; } = string.Empty;

        /// <summary><see cref="ChildFolders"/> を上書きしているか(集合ごとの置き換え)。</summary>
        [ZnProperty]
        public bool HasChildFolders { get; set; }

        [ZnProperty]
        public List<string> ChildFolders { get; set; } = new();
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
