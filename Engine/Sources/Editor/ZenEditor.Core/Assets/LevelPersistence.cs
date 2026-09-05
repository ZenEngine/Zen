using System;
using System.Collections.Generic;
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
    public static class LevelPersistence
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
            var record = new EntityRecord { Id = entity.Id.Value, Name = entity.Name, Visible = entity.Visible };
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
                foreach (EntityRecord record in pending)
                {
                    asset.Entities.Add(HydrateEntity(record, factory));
                }
            }
            asset.BindSchema(factory.Registry);
        }

        private static Entity HydrateEntity(EntityRecord record, EntityFactory factory)
        {
            var entity = new Entity(record.Name) { Id = new EntityId(record.Id), Visible = record.Visible };
            foreach (ComponentRecord componentRecord in record.Components)
            {
                ComponentInstance? component = factory.CreateComponent(componentRecord.TypeName);
                if (component == null)
                {
                    // 未知型(古い保存/スキーマ変更)は落とさず skip — ただし黙らない。
                    // このまま**保存すると当該コンポーネントは消える**(Capture は実体モデルから書くため)。
                    SerializationDiagnostics.WarnOnce(
                        $"hydrate-unknown:{componentRecord.TypeName}",
                        $"[LevelPersistence] 未知のコンポーネント型 '{componentRecord.TypeName}' を skip しました" +
                        $"(エンティティ '{record.Name}'。スキーマずれ/リネーム? このまま保存すると失われます)。");
                    continue;
                }
                component.Id = new ComponentId(componentRecord.Id);
                try
                {
                    StructValueTaggedCodec.Decode(componentRecord.Fields, component.Type, component.Values, factory.Registry);
                }
                catch (Exception exception)
                {
                    // 壊れた fields は既定値のまま(コンポーネント自体は残す)— ただし黙らない。
                    SerializationDiagnostics.WarnOnce(
                        $"hydrate-corrupt:{componentRecord.TypeName}:{record.Name}",
                        $"[LevelPersistence] コンポーネント '{componentRecord.TypeName}'(エンティティ '{record.Name}')の " +
                        $"fields が読めず既定値のままです: {exception.Message}");
                }
                entity.AddComponent(component);
            }
            foreach (EntityRecord child in record.Children)
            {
                entity.Children.Add(HydrateEntity(child, factory));
            }
            return entity;
        }
    }
}
