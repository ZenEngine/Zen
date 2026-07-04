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
        public ulong Id { get; set; }
        public string Name { get; set; } = string.Empty;
        public List<ComponentRecord> Components { get; set; } = new();
        public List<EntityRecord> Children { get; set; } = new();
    }

    /// <summary>コンポーネント 1 個の永続形。Fields は <see cref="StructValueTaggedCodec"/> の ZTBS
    /// (SceneSync の AttachComponent と同一エンコーダ=フィールド名がランタイム reflection との契約)。</summary>
    public sealed class ComponentRecord
    {
        public ulong Id { get; set; }
        public string TypeName { get; set; } = string.Empty;
        public byte[] Fields { get; set; } = Array.Empty<byte>();
    }

    /// <summary>
    /// <see cref="LevelAsset"/> の Entity/ComponentInstance グラフ ⇄ 永続 DTO(<see cref="EntityRecord"/>)の変換。
    /// ComponentInstance は動的型(ZnClass + StructValue)で tagged serializer が直接扱えないため、
    /// 保存は Capture(スキーマ必要)、読込は Hydrate(EntityFactory で型 rebind・未知型は skip)で橋渡しする。
    /// </summary>
    public static class LevelPersistence
    {
        /// <summary>実体モデル(Entities)を永続 DTO ツリーへ写す。</summary>
        public static List<EntityRecord> Capture(LevelAsset asset, TypeRegistry schema)
        {
            var records = new List<EntityRecord>();
            foreach (Entity root in asset.Entities)
            {
                records.Add(CaptureEntity(root, schema));
            }
            return records;
        }

        private static EntityRecord CaptureEntity(Entity entity, TypeRegistry schema)
        {
            var record = new EntityRecord { Id = entity.Id.Value, Name = entity.Name };
            foreach (ComponentInstance component in entity.Components)
            {
                record.Components.Add(new ComponentRecord
                {
                    Id = component.Id.Value,
                    TypeName = component.Type.Name,
                    Fields = StructValueTaggedCodec.Encode(component.Type, component.Values, schema),
                });
            }
            foreach (Entity child in entity.Children)
            {
                record.Children.Add(CaptureEntity(child, schema));
            }
            return record;
        }

        /// <summary>
        /// ロード直後の <see cref="LevelAsset"/>(DTO のみ保持)から実体モデル(Entities)を再構築し、
        /// 以後の保存用にスキーマを bind する。既に実体がある/DTO が無い場合は bind のみ。
        /// 未知のコンポーネント型(スキーマずれ)は skip して続行する。
        /// </summary>
        public static void Hydrate(LevelAsset asset, EntityFactory factory)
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
            var entity = new Entity(record.Name) { Id = new EntityId(record.Id) };
            foreach (ComponentRecord componentRecord in record.Components)
            {
                ComponentInstance? component = factory.CreateComponent(componentRecord.TypeName);
                if (component == null)
                {
                    continue; // 未知型(古い保存/スキーマ変更)は落とさず skip
                }
                component.Id = new ComponentId(componentRecord.Id);
                try
                {
                    StructValueTaggedCodec.Decode(componentRecord.Fields, component.Type, component.Values, factory.Registry);
                }
                catch
                {
                    // 壊れた fields は既定値のまま(コンポーネント自体は残す)。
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
