using System;
using System.Collections.Generic;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// エンティティ部分木の deep clone。値(<see cref="StructValue"/>)は複製し、id は**呼び出し側の採番**で
    /// 振り直す(複製元と id を共有すると索引が壊れる)。
    ///
    /// テンプレート化(選択部分木 → Prefab)と実体化(Prefab → ドキュメント)の両方がこれを使う。
    /// </summary>
    public static class EntityCloner
    {
        /// <summary>
        /// <paramref name="source"/> の部分木を複製する。id は <paramref name="allocateEntityId"/> /
        /// <paramref name="allocateComponentId"/> で採番し、対応関係が要る呼び出し側のために
        /// <paramref name="onCloned"/>(複製元 → 複製先)を通知する。
        /// <paramref name="includeChild"/> が false を返した子(とその子孫)は複製しない(例: 派生個体 = 所有者が別に居る)。
        /// </summary>
        public static Entity Clone(
            Entity source,
            Func<EntityId> allocateEntityId,
            Func<ComponentId> allocateComponentId,
            Action<Entity, Entity>? onCloned = null,
            Func<Entity, bool>? includeChild = null)
        {
            var clone = new Entity(source.Name)
            {
                Id = allocateEntityId(),
                TypeLabel = source.TypeLabel,
                FolderPath = source.FolderPath,
                Visible = source.Visible, // 永続の可視フラグ(保存される状態 = 複製も引き継ぐ)
            };
            clone.ChildFolders.AddRange(source.ChildFolders);
            foreach (ComponentInstance component in source.Components)
            {
                clone.AddComponent(CloneComponent(component, allocateComponentId()));
            }
            foreach (Entity child in source.Children)
            {
                if (includeChild != null && !includeChild(child))
                {
                    continue;
                }
                clone.Children.Add(Clone(child, allocateEntityId, allocateComponentId, onCloned, includeChild));
            }
            onCloned?.Invoke(source, clone);
            return clone;
        }

        /// <summary>コンポーネント 1 個を複製する(型は共有・値は deep copy)。</summary>
        public static ComponentInstance CloneComponent(ComponentInstance source, ComponentId id)
        {
            var values = new StructValue();
            foreach (KeyValuePair<string, PropertyValue> field in source.Values.Fields)
            {
                values.Fields[field.Key] = field.Value.Clone();
            }
            return new ComponentInstance(source.Type, values, source.IsTransform)
            {
                Id = id,
                Name = source.Name,
            };
        }
    }
}
