using System.Collections.Generic;
using ZenEditor.Reflection;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 1 シーン(レベル/ワールド)を表すアセット。<see cref="Entity"/> のツリーを保持する。
    /// ツリーの編集(追加/削除/移動)は <see cref="LevelDocument"/>(唯一の編集入口)が行う。
    /// </summary>
    public class LevelAsset : Asset
    {
        private TypeRegistry? _schema;                 // Capture(保存)用。Hydrate 時に bind(直列化外=private field)
        private List<EntityRecord>? _pendingRecords;   // ロード直後の DTO(Hydrate が実体化するまで保持)

        /// <summary>レベルの表示名(アウトライナーのルート行に出す)。</summary>
        public string Name { get; set; } = string.Empty;

        /// <summary>レベル直下のエンティティ(実体モデル)。get-only=直列化対象外(直列化は <see cref="Persisted"/>)。</summary>
        public List<Entity> Entities { get; } = new();

        /// <summary>
        /// エンティティ/コンポーネントの永続形。tagged serializer はこのプロパティ経由で読み書きする:
        /// 保存時は getter が実体モデルを <see cref="LevelPersistence.Capture"/> で写し(schema 未 bind なら
        /// ロード時 DTO をそのまま返す=劣化なし)、ロード時は setter が DTO を保留し
        /// <see cref="LevelPersistence.Hydrate"/>(SceneService の open 経路)が実体化する。
        /// </summary>
        public List<EntityRecord> Persisted
        {
            get => _schema != null ? LevelPersistence.Capture(this, _schema) : _pendingRecords ?? new List<EntityRecord>();
            set => _pendingRecords = value;
        }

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
