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
        [ZnProperty] public List<DocumentExtensionRecord> Extensions { get; set; } = new();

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
