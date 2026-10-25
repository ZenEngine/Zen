using ZenEditor.Core.Serialization;
using System.Collections.Generic;
using ZenEditor.Reflection;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// エンティティツリーを持つアセットの基底(レベル / Prefab)。<see cref="EntityDocument"/> はこの型を編集する
    /// ので、レベルと Prefab が **同一の hydrate/capture 経路**(id 採番・索引・Undo・変更コマンド)に乗る。
    ///
    /// <para>
    /// **派生エンティティは永続化しない**: <see cref="Entity.DerivedFrom"/> が非 null のもの(= 何かが生成した
    /// もの。例: Prefab インスタンスの中身)は <see cref="LevelPersistence.Capture"/> が除外し、所有者が
    /// <see cref="Extensions"/> のブロブから再構築する。マージ済みの結果を保存してしまうと、元テンプレートの
    /// 更新を配置済みインスタンスへ伝播する手段が原理的に失われるため。
    /// </para>
    /// </summary>
    public abstract class EntityAsset : Asset
    {
        private TypeRegistry? _schema;                 // Capture(保存)用。Hydrate 時に bind(直列化外=private field)
        private List<EntityRecord>? _pendingRecords;   // ロード直後の DTO(Hydrate が実体化するまで保持)

        /// <summary>表示名(アウトライナーのルート行に出す)。</summary>
        [ZnProperty] public string Name { get; set; } = string.Empty;

        /// <summary>
        /// これまでに採番した永続 <see cref="EntityId"/> の最大値(**採番上限**)。削除した個体の番号を別の個体へ
        /// 割り当てないために保存する — 現存する最大 id から採番を再開すると、末尾の個体を消して保存・再読み込みした後、
        /// 次に作った個体が同じ番号になり、残っていた参照(オブジェクト参照 / Prefab の上書きの宛先)が別物を黙って指す。
        /// 0 = 旧データ(現存する id から再開する)。書き込むのは <see cref="EntityDocument"/>(保存の直前)。
        /// </summary>
        [ZnProperty]
        [System.ComponentModel.Browsable(false)]
        public ulong EntityIdHighWater { get; set; }

        /// <summary><see cref="EntityIdHighWater"/> のコンポーネント id 版。</summary>
        [ZnProperty]
        [System.ComponentModel.Browsable(false)]
        public ulong ComponentIdHighWater { get; set; }

        /// <summary>
        /// 明示的に作られたアウトライナーのフォルダ(Docs/Design/OutlinerFolders.md)。空のフォルダも残すために保存する。
        /// 表示されるフォルダ = これ ∪ ルートエンティティの <see cref="Entity.FolderPath"/> の全祖先(こちらに無くても出る)。
        /// 編集は <c>AddEntityFolder</c>/<c>RemoveEntityFolder</c>(Undo 可)経由。
        /// </summary>
        [ZnProperty]
        [System.ComponentModel.Browsable(false)]
        public List<string> Folders { get; set; } = new();

        /// <summary>直下のエンティティ(実体モデル)。get-only=直列化対象外(直列化は <see cref="Persisted"/>)。</summary>
        public List<Entity> Entities { get; } = new();

        /// <summary>
        /// エンティティ/コンポーネントの永続形。tagged serializer はこのプロパティ経由で読み書きする:
        /// 保存時は getter が実体モデルを <see cref="LevelPersistence.Capture"/> で写し(schema 未 bind なら
        /// ロード時 DTO をそのまま返す=劣化なし)、ロード時は setter が DTO を保留し
        /// <see cref="LevelPersistence.Hydrate"/>(SceneService の open 経路)が実体化する。
        /// </summary>
        [ZnProperty]
        [System.ComponentModel.Browsable(false)] // 詳細パネル(ConfigReflector)が値を読むたびにレベル全体を Capture するのを防ぐ(2026-09-06 実害: UI スレッドが数秒/プロパティで固まる)
        public List<EntityRecord> Persisted
        {
            get => _schema != null ? LevelPersistence.Capture(this, _schema) : _pendingRecords ?? new List<EntityRecord>();
            set => _pendingRecords = value;
        }

        /// <summary>
        /// モジュールが所有する不透明な拡張ブロブ(Kind → データ)。**Core は中身を知らない**。
        /// 例: Prefab モジュールが「どの Prefab をどこに置き、何を上書きしたか」をここへ書く。
        /// 読み書きは <see cref="IEntityDocumentExtension"/> の実装が行い、呼び出しは <see cref="EntityDocument"/>。
        /// </summary>
        [ZnProperty]
        [System.ComponentModel.Browsable(false)] // 不透明なブロブ(中身の読み書きは拡張の実装)。詳細パネル・assets.describe に出さない
        public List<DocumentExtensionRecord> Extensions { get; set; } = new();

        /// <summary>保存時の Capture に使うスキーマを bind する(Hydrate が呼ぶ)。</summary>
        public void BindSchema(TypeRegistry schema) => _schema = schema;

        /// <summary>ロード時に保留した DTO を取り出す(Hydrate 専用・1 回限り)。</summary>
        public List<EntityRecord>? TakePendingRecords()
        {
            List<EntityRecord>? records = _pendingRecords;
            _pendingRecords = null;
            return records;
        }
    }
}
