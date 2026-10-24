using System;
using System.Collections.Generic;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// オブジェクト参照の**付け替え表**(旧個体 → 新個体)。構造を変える操作(Prefab 化 / Unpack / 複製 / ペースト)が
    /// 共通で使う(<c>Docs/Design/EntityReference.md</c> §3 方針 3・第 1 段階)。
    ///
    /// <para>
    /// 「どの参照が対象か」は参照値の文字面ではなく **identity の一致**で決める(表に載っている個体を指す値だけが変わる)。
    /// 適用範囲は操作が決める: 複製は複製側の値だけ、Prefab 化 / Unpack は編集ドキュメント全体
    /// (<see cref="RewriteDocument"/>)。読み書きできない参照元(別のドキュメント)には届かない = そちらは Missing になる。
    /// </para>
    /// </summary>
    public sealed class SceneObjectRemap
    {
        private readonly Dictionary<string, SceneObjectRef> _entities = new(StringComparer.Ordinal);
        private readonly Dictionary<string, SceneObjectRef> _components = new(StringComparer.Ordinal);

        public int Count => _entities.Count;

        /// <summary>
        /// 旧個体 → 新個体の対応を 1 件足す。コンポーネントは**並び順で対にする**(<see cref="EntityCloner"/> は
        /// 順序を保って複製する = 操作そのものが持つ対応。型や名前から推測しているのではない)。
        /// <paramref name="to"/> は新個体を指す参照値(スコープは呼び出し側が決める)。新しいコンポーネントは新個体と
        /// **同じドキュメントが定義する** = 同じスコープ + <paramref name="toComponentIds"/>。
        /// </summary>
        public void Add(Entity from, SceneObjectRef to, IReadOnlyList<ComponentInstance> fromComponents,
            IReadOnlyList<ulong> toComponentIds)
        {
            _entities[SceneObjectIdentity.EntityPath(from)] = to;
            for (int i = 0; i < fromComponents.Count && i < toComponentIds.Count; i++)
            {
                _components[SceneObjectIdentity.ComponentKey(fromComponents[i])] =
                    SceneObjectRef.ForComponent(to.Instances, toComponentIds[i]);
            }
        }

        /// <summary>
        /// 旧 Entity → 新 Entity の対応を 1 件足す(新個体が既にドキュメントの個体として名乗れるとき。派生個体を含む)。
        /// 新しい側の参照値は <see cref="SceneObjectIdentity"/> そのもの。コンポーネントは対にしない(<see cref="AddComponent"/>)。
        /// </summary>
        public void AddEntity(Entity from, Entity to) =>
            _entities[SceneObjectIdentity.EntityPath(from)] = SceneObjectIdentity.Of(to);

        /// <summary>旧コンポーネント → 新コンポーネントの対応を 1 件足す(対応は呼び出し側が同一性で決める)。</summary>
        public void AddComponent(ComponentInstance from, ComponentInstance to) =>
            _components[SceneObjectIdentity.ComponentKey(from)] = SceneObjectIdentity.Of(to);

        /// <summary>表に載っている個体を指す参照なら、新個体を指す値を返す。</summary>
        public bool TryMap(SceneObjectRef reference, out SceneObjectRef mapped)
        {
            mapped = reference;
            if (!reference.IsValid)
            {
                return false;
            }
            // 載っていない(複製元に居なかった / スコープの外)= 値は変えない。
            if (!(reference.IsComponent ? _components : _entities).TryGetValue(reference.Key, out SceneObjectRef found))
            {
                return false;
            }
            mapped = found;
            return true;
        }

        /// <summary>表に載っていれば新個体、載っていなければそのまま。</summary>
        public SceneObjectRef MapOrKeep(SceneObjectRef reference) => TryMap(reference, out SceneObjectRef mapped) ? mapped : reference;

        /// <summary>表に載っていれば新個体、載っていなければ**参照なし**(スコープの外を保存できない場所へ書くとき)。</summary>
        public SceneObjectRef MapOrClear(SceneObjectRef reference) => TryMap(reference, out SceneObjectRef mapped) ? mapped : SceneObjectRef.None;

        /// <summary>表に載っていない有効な参照を 1 つでも持つか(= スコープの外を指している値がある)。</summary>
        public bool HasUnmapped(ComponentInstance component, TypeRegistry registry)
        {
            foreach (SceneObjectRef reference in SceneObjectRefs.Enumerate(component.Type, component.Values, registry))
            {
                if (!TryMap(reference, out _))
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>
        /// 編集ドキュメントの中の全参照を付け替える。値が変わったコンポーネントごとに
        /// <see cref="SetComponentValuesChange"/> を適用する(= Undo できる・SceneSync が送り直す・派生個体の値は
        /// 保存時に上書きとして拾われる)。呼び出し側が Undo のスコープを張っていれば 1 操作にまとまる。
        /// 戻り値 = 書き換えたコンポーネント数。
        /// </summary>
        public int RewriteDocument(EntityDocument document, TypeRegistry registry, Func<Entity, bool>? skip = null)
        {
            if (Count == 0)
            {
                return 0;
            }
            var pending = new List<(EntityId Owner, ComponentInstance Component, StructValue Values)>();
            foreach (SceneObjectIndex.Item item in new SceneObjectIndex(document).Items)
            {
                if (skip != null && skip(item.Entity))
                {
                    continue;
                }
                foreach (ComponentInstance component in item.Entity.Components)
                {
                    var values = (StructValue)component.Values.Clone();
                    if (SceneObjectRefs.Rewrite(component.Type, values, registry, MapOrKeep))
                    {
                        pending.Add((item.Entity.Id, component, values));
                    }
                }
            }
            foreach ((EntityId owner, ComponentInstance component, StructValue values) in pending)
            {
                document.ApplyLocalChange(new SetComponentValuesChange(owner, component, values));
            }
            return pending.Count;
        }
    }
}
