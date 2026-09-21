using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 個体(Entity / コンポーネント)の **identity** の計算(<c>Docs/Design/EntityReference.md</c> §3)。
    /// エディタのピッカー・Missing 表示・cook の id 変換が同じ規則を使う(単一の真実)。
    ///
    /// <list type="bullet">
    /// <item>派生個体(Prefab の中身)= マーカ(<see cref="IDerivedIdentity"/>)が名乗る「インスタンスの連鎖 + 元要素の id」</item>
    /// <item>派生でない個体(直置き / このドキュメントがインスタンス側で追加したもの)= 保存されている自分の id(スコープなし)</item>
    /// <item>コンポーネントは所有 Entity にぶら下げない: キー = **定義したドキュメントのスコープ + id**(<c>"7/3/#5"</c> / <c>"#5"</c>)</item>
    /// </list>
    /// </summary>
    public static class SceneObjectIdentity
    {
        /// <summary>Entity のパス(<see cref="SceneObjectRef.EntityPath"/> と同じ形)。</summary>
        public static string EntityPath(Entity entity) => entity.DerivedFrom is IDerivedIdentity derived
            ? derived.IdentityEntityPath
            : entity.Id.Value.ToString(CultureInfo.InvariantCulture);

        /// <summary>コンポーネントのキー(<see cref="SceneObjectRef.Key"/> と同じ形)。</summary>
        public static string ComponentKey(ComponentInstance component) => component.DerivedFrom is IDerivedIdentity derived
            ? SceneObjectRef.ComponentKey(derived.IdentityComponentScope, derived.IdentityComponentId)
            : SceneObjectRef.ComponentKey(string.Empty, component.Id.Value);

        /// <summary>Entity を指す参照値。</summary>
        public static SceneObjectRef Of(Entity entity) => SceneObjectRef.Parse(EntityPath(entity));

        /// <summary>コンポーネントを指す参照値(所有 Entity は値に含めない。解決のときに索引から分かる)。</summary>
        public static SceneObjectRef Of(ComponentInstance component) => SceneObjectRef.Parse(ComponentKey(component));
    }

    /// <summary>
    /// ドキュメントの中の個体を identity で引く索引(使うたびに作る使い捨て。ドキュメントの変更を追跡しない)。
    /// ピッカーの候補列挙と、参照値の解決(見つからなければ Missing)に使う。
    /// </summary>
    public sealed class SceneObjectIndex
    {
        /// <summary>索引の 1 行。<see cref="DisplayPath"/> は <c>"Parent/Child"</c>(Outliner の並び)。</summary>
        public sealed record Item(Entity Entity, string IdentityPath, string DisplayPath);

        private readonly Dictionary<string, Item> _byPath = new(StringComparer.Ordinal);
        private readonly Dictionary<string, (Item Owner, ComponentInstance Component)> _components = new(StringComparer.Ordinal);
        private readonly List<string> _duplicateKeys = new();
        private readonly List<Item> _items = new();

        public SceneObjectIndex(IEnumerable<Entity> roots)
        {
            foreach (Entity root in roots)
            {
                Add(root, string.Empty);
            }
        }

        public SceneObjectIndex(EntityDocument document) : this(document.Asset.Entities)
        {
        }

        /// <summary>全 Entity(親 → 子の順)。</summary>
        public IReadOnlyList<Item> Items => _items;

        /// <summary>
        /// 同じキーを名乗る個体が 2 つ以上あったキー(壊れたデータ / 採番の不具合)。解決は最初の 1 個を返すが、
        /// 取り違えを黙って通さないよう、呼び出し側が診断に使える形で残す。
        /// </summary>
        public IReadOnlyList<string> DuplicateKeys => _duplicateKeys;

        private void Add(Entity entity, string parentDisplay)
        {
            string display = string.IsNullOrEmpty(parentDisplay) ? entity.Name : $"{parentDisplay}/{entity.Name}";
            var item = new Item(entity, SceneObjectIdentity.EntityPath(entity), display);
            _items.Add(item);
            if (!_byPath.TryAdd(item.IdentityPath, item))
            {
                _duplicateKeys.Add(item.IdentityPath);
            }
            foreach (ComponentInstance component in entity.Components)
            {
                string key = SceneObjectIdentity.ComponentKey(component);
                if (!_components.TryAdd(key, (item, component)))
                {
                    _duplicateKeys.Add(key);
                }
            }
            foreach (Entity child in entity.Children)
            {
                Add(child, display);
            }
        }

        /// <summary>
        /// 参照値を解決する。Entity への参照 = (Entity, null)。コンポーネントへの参照 = (所有 Entity, コンポーネント)。
        /// 見つからなければ両方 null(コンポーネントのキーは所有 Entity を含まないので「Entity だけ居る」は無い)。
        /// </summary>
        public (Entity? Entity, ComponentInstance? Component) Resolve(SceneObjectRef reference)
        {
            if (!reference.IsValid)
            {
                return (null, null);
            }
            if (reference.IsComponent)
            {
                return _components.TryGetValue(reference.Key, out (Item Owner, ComponentInstance Component) found)
                    ? (found.Owner.Entity, found.Component)
                    : (null, null);
            }
            return _byPath.TryGetValue(reference.Key, out Item? item) ? (item.Entity, null) : (null, null);
        }

        /// <summary>
        /// コンポーネント参照の候補(型制約つき)。<paramref name="componentTypeName"/> が null/空 = 型を問わない。
        /// 型制約は**継承を辿る**(基底型の制約には派生型のコンポーネントも該当する)。
        /// </summary>
        public IEnumerable<(Item Item, ComponentInstance Component)> Components(string? componentTypeName, TypeRegistry registry)
        {
            foreach (Item item in _items)
            {
                foreach (ComponentInstance component in item.Entity.Components)
                {
                    if (IsA(component.Type, componentTypeName, registry))
                    {
                        yield return (item, component);
                    }
                }
            }
        }

        /// <summary><paramref name="type"/> が <paramref name="typeName"/>(またはその派生)か。制約なしは常に true。</summary>
        public static bool IsA(ZnClass type, string? typeName, TypeRegistry registry)
        {
            if (string.IsNullOrEmpty(typeName))
            {
                return true;
            }
            ZnClass? current = type;
            for (int depth = 0; current != null && depth < 64; depth++)
            {
                if (string.Equals(current.Name, typeName, StringComparison.Ordinal))
                {
                    return true;
                }
                current = current.BaseId is { } baseId ? registry.FindClass(baseId) : null;
            }
            return false;
        }
    }
}
