using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>エンティティ 1 個の永続形(DTO)。tagged serializer が読み書きできる素の POCO。</summary>
    public sealed class EntityRecord
    {
        [ZnProperty] public ulong Id { get; set; }
        [ZnProperty] public string Name { get; set; } = string.Empty;
        [ZnProperty] public List<ComponentRecord> Components { get; set; } = new();
        [ZnProperty] public List<EntityRecord> Children { get; set; } = new();
        /// <summary>永続の可視フラグ(<see cref="Entity.Visible"/>)。旧ファイルは省略 = true。</summary>
        [ZnProperty] public bool Visible { get; set; } = true;
        /// <summary>アウトライナーのフォルダ(<see cref="Entity.FolderPath"/>)。旧ファイルは省略 = フォルダ無し。</summary>
        [ZnProperty] public string FolderPath { get; set; } = string.Empty;
        /// <summary>子を整理する明示のフォルダ(<see cref="Entity.ChildFolders"/>)。旧ファイルは省略 = 無し。</summary>
        [ZnProperty] public List<string> ChildFolders { get; set; } = new();
    }

    /// <summary>コンポーネント 1 個の永続形。Fields は <see cref="StructValueTaggedCodec"/> の ZTBS
    /// (SceneSync の AttachComponent と同一エンコーダ=フィールド名がランタイム reflection との契約)。</summary>
    public sealed class ComponentRecord
    {
        [ZnProperty] public ulong Id { get; set; }
        [ZnProperty] public string TypeName { get; set; } = string.Empty;
        [ZnProperty] public byte[] Fields { get; set; } = Array.Empty<byte>();
    }

    /// <summary>
    /// <see cref="EntityAsset"/>(レベル / Prefab)の Entity/ComponentInstance グラフ ⇄ 永続 DTO(<see cref="EntityRecord"/>)の変換。
    /// ComponentInstance は動的型(ZnClass + StructValue)で tagged serializer が直接扱えないため、
    /// 保存は Capture(スキーマ必要)、読込は Hydrate(EntityFactory で型 rebind・未知型は skip)で橋渡しする。
    /// </summary>
    public static class EntityAssetPersistence
    {
        /// <summary>
        /// 実体モデル(Entities)を永続 DTO ツリーへ写す。
        /// **派生エンティティ/コンポーネント(<c>DerivedFrom != null</c>)は書かない** —— それらは
        /// テンプレートから再構築されるものなので、マージ結果を焼くと元の更新が伝播しなくなる。
        /// 退避が要る編集(上書き等)は、所有者が <see cref="IEntityDocumentExtension.Capture"/> で
        /// **この直前に** 拡張ブロブへ書く(<see cref="IAssetSession.PrepareForSave"/> の順序契約)。
        /// </summary>
        public static List<EntityRecord> Capture(EntityAsset asset, TypeRegistry schema)
        {
            var records = new List<EntityRecord>();
            foreach (Entity root in asset.Entities)
            {
                if (root.DerivedFrom != null)
                {
                    continue; // 派生ルート = 部分木ごと所有者の持ち物
                }
                records.Add(CaptureEntity(root, schema));
            }
            return records;
        }

        private static EntityRecord CaptureEntity(Entity entity, TypeRegistry schema)
        {
            var record = new EntityRecord
            {
                Id = entity.Id.Value, Name = entity.Name, Visible = entity.Visible, FolderPath = entity.FolderPath,
                ChildFolders = entity.ChildFolders.ToList(),
            };
            foreach (ComponentInstance component in entity.Components)
            {
                if (component.DerivedFrom != null)
                {
                    continue;
                }
                record.Components.Add(new ComponentRecord
                {
                    Id = component.Id.Value,
                    TypeName = component.Type.Name,
                    Fields = StructValueTaggedCodec.Encode(component.Type, component.Values, schema),
                });
            }
            foreach (Entity child in entity.Children)
            {
                if (child.DerivedFrom != null)
                {
                    continue;
                }
                record.Children.Add(CaptureEntity(child, schema));
            }
            return record;
        }

        /// <summary>
        /// ロード直後の <see cref="LevelAsset"/>(DTO のみ保持)から実体モデル(Entities)を再構築し、
        /// 以後の保存用にスキーマを bind する。既に実体がある/DTO が無い場合は bind のみ。
        /// 未知のコンポーネント型(スキーマずれ)は skip して続行する。
        /// </summary>
        public static void Hydrate(EntityAsset asset, EntityFactory factory)
        {
            List<EntityRecord>? pending = asset.TakePendingRecords();
            if (pending != null && asset.Entities.Count == 0)
            {
                var synthesized = new List<ComponentInstance>();
                foreach (EntityRecord record in pending)
                {
                    asset.Entities.Add(HydrateEntity(record, factory, synthesized));
                }
                // 移行で生やしたコンポーネントに、既存のどれとも衝突しない id を付ける(EntityDocument は
                // 既存 id の最大から採番するので、ここで最大+1 を振れば以後も衝突しない)。
                if (synthesized.Count > 0)
                {
                    // 保存された採番上限より上から振る(削除済みの番号を再利用しない)。振った分は上限へ反映する。
                    ulong next = Math.Max(MaxComponentId(asset.Entities), asset.ComponentIdHighWater);
                    foreach (ComponentInstance component in synthesized)
                    {
                        component.Id = new ComponentId(++next);
                    }
                    asset.ComponentIdHighWater = Math.Max(asset.ComponentIdHighWater, next);
                }
            }
            asset.BindSchema(factory.Registry);
        }

        private static ulong MaxComponentId(IEnumerable<Entity> entities)
        {
            ulong max = 0;
            foreach (Entity entity in entities)
            {
                foreach (ComponentInstance component in entity.Components)
                {
                    max = Math.Max(max, component.Id.Value);
                }
                max = Math.Max(max, MaxComponentId(entity.Children));
            }
            return max;
        }

        private static Entity HydrateEntity(EntityRecord record, EntityFactory factory, List<ComponentInstance> synthesized)
        {
            var entity = new Entity(record.Name)
            {
                Id = new EntityId(record.Id),
                Visible = record.Visible,
                FolderPath = EntityFolderPath.Normalize(record.FolderPath),
            };
            entity.ChildFolders.AddRange(record.ChildFolders.Select(EntityFolderPath.Normalize).Where(path => path.Length > 0));
            bool legacyCollision = false;
            foreach (ComponentRecord componentRecord in record.Components)
            {
                // 旧 StaticMeshComponent._collisionEnabled(Collision.md §3-6)。true なら後段で MeshCollider を生やす。
                IReadOnlySet<string>? tolerate = null;
                if (LegacyCollisionMigration.TryReadLegacyFlag(componentRecord, out bool enabled))
                {
                    legacyCollision = enabled;
                    tolerate = LegacyCollisionMigration.TolerantFields;
                }
                ComponentInstance? component = factory.CreateComponent(componentRecord.TypeName);
                if (component == null)
                {
                    // 未知型(古い保存/スキーマ変更)は落とさず skip — ただし黙らない。
                    // このまま**保存すると当該コンポーネントは消える**(Capture は実体モデルから書くため)。
                    SerializationDiagnostics.WarnOnce(
                        $"hydrate-unknown:{componentRecord.TypeName}",
                        $"[EntityAssetPersistence] 未知のコンポーネント型 '{componentRecord.TypeName}' を skip しました" +
                        $"(エンティティ '{record.Name}'。スキーマずれ/リネーム? このまま保存すると失われます)。");
                    continue;
                }
                component.Id = new ComponentId(componentRecord.Id);
                try
                {
                    StructValueTaggedCodec.Decode(componentRecord.Fields, component.Type, component.Values, factory.Registry, tolerate);
                }
                catch (Exception exception)
                {
                    // 壊れた fields は既定値のまま(コンポーネント自体は残す)— ただし黙らない。
                    SerializationDiagnostics.WarnOnce(
                        $"hydrate-corrupt:{componentRecord.TypeName}:{record.Name}",
                        $"[EntityAssetPersistence] コンポーネント '{componentRecord.TypeName}'(エンティティ '{record.Name}')の " +
                        $"fields が読めず既定値のままです: {exception.Message}");
                }
                entity.AddComponent(component);
            }
            if (legacyCollision && LegacyCollisionMigration.SynthesizeMeshCollider(entity, factory) is { } collider)
            {
                synthesized.Add(collider); // id は Hydrate が最後にまとめて付ける
            }
            foreach (EntityRecord child in record.Children)
            {
                entity.Children.Add(HydrateEntity(child, factory, synthesized));
            }
            return entity;
        }
    }
}
