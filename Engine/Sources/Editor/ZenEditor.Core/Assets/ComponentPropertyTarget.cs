using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 文書に属するコンポーネントを詳細パネルで編集する対象(Docs/Design/SceneEditModel.md §3.1)。
    /// スロットは持ち主(文書)付き = 書き込みは <see cref="EntityDocument.ApplyLocalChanges"/> の <see cref="SetComponentValuesChange"/>
    /// として確定する(Undo・dirty・<see cref="EntityDocument.Changed"/> がほかの編集と同じ 1 経路)。
    /// </summary>
    public sealed class ComponentPropertyTarget : IPropertyTarget
    {
        public ComponentPropertyTarget(EntityDocument document, EntityId entity, ComponentInstance component)
        {
            Document = document ?? throw new ArgumentNullException(nameof(document));
            Entity = entity;
            Component = component ?? throw new ArgumentNullException(nameof(component));
        }

        public EntityDocument Document { get; }

        public EntityId Entity { get; }

        public ComponentInstance Component { get; }

        public IValueSlot Slot(Property field) => new ComponentValueSlot(Document.ValueOwner, this,
            () => Component.Values.Field(field.Name),
            value => Component.Values.Fields[field.Name] = value);

        /// <summary>持ち主付きのスロット。子・要素へ降りても同じ持ち主と対象を引き継ぐ。</summary>
        private sealed class ComponentValueSlot(
            IValueSlotOwner owner, ComponentPropertyTarget target, Func<PropertyValue?> get, Action<PropertyValue> set) : IOwnedValueSlot
        {
            public IValueSlotOwner Owner => owner;

            public object Target => target;

            public PropertyValue? Get() => get();

            public void Set(PropertyValue value) => set(value);

            public IValueSlot Child(Property field) => new ComponentValueSlot(owner, target,
                () => (get() as StructValue)?.Field(field.Name),
                value =>
                {
                    if (get() is StructValue parent)
                    {
                        parent.Fields[field.Name] = value;
                    }
                });

            public IValueSlot Element(int index) => new ComponentValueSlot(owner, target,
                () => get() is ArrayValue array && index >= 0 && index < array.Items.Count ? array.Items[index] : null,
                value =>
                {
                    if (get() is ArrayValue array && index >= 0 && index < array.Items.Count)
                    {
                        array.Items[index] = value;
                    }
                });
        }
    }

    /// <summary>
    /// 文書を持ち主とする確定(<see cref="IValueSlotOwner"/>)。スロットへの書き込み(子・要素のパス処理はスロットのまま)を
    /// コンポーネント単位の「書く前 / 書いた後」に写し、書く前へ戻してから <see cref="SetComponentValuesChange"/> の 1 バッチで適用する。
    /// </summary>
    internal sealed class EntityDocumentValueOwner(EntityDocument document) : IValueSlotOwner
    {
        public IUndoRedo History => document.Undo;

        public bool Commit(string label, IReadOnlyList<IOwnedValueSlot> slots, Action writeLive, Action<UndoOrigin>? notify)
        {
            // 確定の単位はコンポーネント(複数選択で同じコンポーネントが重ならない前提でも、参照で重複を除く)。
            ComponentPropertyTarget[] targets = slots
                .Select(slot => (ComponentPropertyTarget)slot.Target)
                .DistinctBy(target => target.Component)
                .ToArray();
            var before = new StructValue[targets.Length];
            for (int i = 0; i < targets.Length; i++)
            {
                before[i] = (StructValue)targets[i].Component.Values.Clone();
            }
            try
            {
                writeLive();
            }
            catch
            {
                Restore(targets, before);
                throw;
            }

            var changes = new List<SetComponentValuesChange>(targets.Length);
            var after = new StructValue[targets.Length];
            for (int i = 0; i < targets.Length; i++)
            {
                after[i] = (StructValue)targets[i].Component.Values.Clone();
            }
            // 書く前へ戻す = SetComponentValuesChange が初回適用で捕まえる旧値が「書く前」になる。
            Restore(targets, before);
            for (int i = 0; i < targets.Length; i++)
            {
                ComponentPropertyTarget target = targets[i];
                // 行を組んだ後に文書から外れた対象(削除・切り替え)へは書かない(書いても保存・同期されない)。
                bool attached = document.Index.TryGetEntity(target.Entity, out Entity entity)
                    && entity.Components.Contains(target.Component);
                if (attached && !PropertyValueComparer.Equal(before[i], after[i]))
                {
                    changes.Add(new SetComponentValuesChange(target.Entity, target.Component, after[i]));
                }
            }
            if (changes.Count == 0)
            {
                return false;
            }
            document.ApplyValueChanges(changes, label, notify);
            return true;
        }

        private static void Restore(ComponentPropertyTarget[] targets, StructValue[] values)
        {
            for (int i = 0; i < targets.Length; i++)
            {
                StructValue live = targets[i].Component.Values; // 差し替えず中身を入れ替える(詳細パネルが参照を握っている)
                live.Fields.Clear();
                foreach (KeyValuePair<string, PropertyValue> field in values[i].Fields)
                {
                    live.Fields[field.Key] = field.Value.Clone();
                }
            }
        }
    }
}
