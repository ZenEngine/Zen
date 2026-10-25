using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 旧 <c>StaticMeshComponent._collisionEnabled</c>(bool・既定 true)からの読み替え(Docs/Design/Collision.md §3-6)。
    /// 当たり判定は明示の <c>MeshColliderComponent</c> が担うようになった(D4: 暗黙経路なし)ので、
    /// 旧フィールドを持つ保存データは**現行挙動を保存する**形で読み替える:
    /// <list type="bullet">
    /// <item>true → 同エンティティに <c>MeshColliderComponent{ _mode = AssetDefault }</c> を生やす(アセット既定 = 従来の凸包優先)</item>
    /// <item>false → 何も生やさない(明示コライダーが無い = 当たらない。旧挙動と同じ)</item>
    /// </list>
    /// レベル(<see cref="EntityAssetPersistence"/>)と Prefab テンプレート(Prefab モジュールのマージ)の両方がこれを通す。
    /// 適用はメモリ上(次回保存で確定)。スキーマに MeshColliderComponent が無い(古い SchemaDump)場合は何もしない。
    /// </summary>
    public static class LegacyCollisionMigration
    {
        public const string StaticMeshTypeName = "StaticMeshComponent";
        public const string MeshColliderTypeName = "MeshColliderComponent";
        public const string LegacyField = "_collisionEnabled";
        public const string ModeField = "_mode";
        /// <summary><c>MeshCollisionMode::None</c>(C++ と同番号)。Prefab インスタンスの false 上書きの読み替え先。</summary>
        public const long ModeNone = 1;

        /// <summary>この record が旧フィールドを持つ StaticMeshComponent なら、その値を返す。</summary>
        public static bool TryReadLegacyFlag(ComponentRecord record, out bool enabled)
        {
            enabled = false;
            return record.TypeName == StaticMeshTypeName
                && StructValueTaggedCodec.TryReadTopLevelBool(record.Fields, LegacyField, out enabled);
        }

        /// <summary>Decode に渡す「黙って捨ててよい旧フィールド」集合(未知フィールド警告を出さない)。</summary>
        public static readonly IReadOnlySet<string> TolerantFields = new HashSet<string> { LegacyField };

        /// <summary>エンティティに MeshCollider が無ければ生やす(スキーマに型が無ければ null)。Id は呼び出し側が付ける。</summary>
        public static ComponentInstance? SynthesizeMeshCollider(Entity entity, EntityFactory factory)
        {
            if (entity.Components.Any(c => c.Type.Name == MeshColliderTypeName))
            {
                return null;
            }
            ComponentInstance? collider = factory.CreateComponent(MeshColliderTypeName);
            if (collider == null)
            {
                SerializationDiagnostics.WarnOnce(
                    "legacy-collision:no-schema",
                    $"[Collision] 旧 {StaticMeshTypeName}.{LegacyField}=true を読みましたが、スキーマに {MeshColliderTypeName} が無いため" +
                    "移行できません(SchemaDump を更新してください。このまま保存すると当たり判定が消えます)。");
                return null;
            }
            entity.AddComponent(collider);
            SerializationDiagnostics.WarnOnce(
                "legacy-collision:migrated",
                $"[Collision] 旧 {StaticMeshTypeName}.{LegacyField} を {MeshColliderTypeName} へ読み替えました(保存で確定します)。");
            return collider;
        }
    }
}
