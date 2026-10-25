using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using ZenEditor.Core.Assets;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// エンティティの木を読む op(<c>world.list-entities</c> / <c>world.find-entity</c> / 旧 <c>level.entity.list</c>)の共通の走査と絞り込み。
    /// 読むだけ(文書を変えない)。走査は深さ優先・兄弟順で、条件に合わない個体の子も辿る。
    /// </summary>
    internal static class EntityListing
    {
        /// <summary>走査の 1 個体。<see cref="Path"/> = ルートからの名前の経路、<see cref="Depth"/> = 走査の起点からの深さ。</summary>
        public readonly record struct Visit(Entity Entity, EntityId Parent, string Path, int Depth);

        /// <summary>
        /// 走査の起点。<paramref name="start"/> が null なら文書のルートすべて、あれば その個体(経路は索引で親を遡って作る)。
        /// </summary>
        public static IEnumerable<(Entity Entity, EntityId Parent, string Path)> Roots(EntityDocument document, Entity? start) =>
            start == null
                ? document.Asset.Entities.Select(e => (e, EntityId.None, e.Name))
                : [(start, document.Index.ParentOf(start.Id), PathOf(document, start))];

        /// <summary>深さ優先・兄弟順に辿る。<paramref name="maxDepth"/> = 起点からの深さの上限(0 = 無制限)。</summary>
        public static IEnumerable<Visit> Walk(IEnumerable<(Entity Entity, EntityId Parent, string Path)> roots, int maxDepth)
        {
            foreach ((Entity entity, EntityId parent, string path) in roots)
            {
                foreach (Visit visit in Walk(entity, parent, path, 0, maxDepth))
                {
                    yield return visit;
                }
            }
        }

        private static IEnumerable<Visit> Walk(Entity entity, EntityId parent, string path, int depth, int maxDepth)
        {
            yield return new Visit(entity, parent, path, depth);
            if (maxDepth != 0 && depth >= maxDepth)
            {
                yield break;
            }
            foreach (Entity child in entity.Children)
            {
                foreach (Visit visit in Walk(child, entity.Id, path + "/" + child.Name, depth + 1, maxDepth))
                {
                    yield return visit;
                }
            }
        }

        /// <summary>文書の全エンティティ数(ルートの部分木の合計)。</summary>
        public static int CountAll(EntityDocument document) => document.Asset.Entities.Sum(CountSubtree);

        private static int CountSubtree(Entity entity) => 1 + entity.Children.Sum(CountSubtree);

        /// <summary>ルートからの名前の経路(索引で親を遡る。索引に無い親は <c>#id</c>)。</summary>
        public static string PathOf(EntityDocument document, Entity entity)
        {
            var names = new List<string> { entity.Name };
            for (EntityId cursor = document.Index.ParentOf(entity.Id); cursor.IsValid; cursor = document.Index.ParentOf(cursor))
            {
                names.Add(document.Index.TryGetEntity(cursor, out Entity parent) ? parent.Name : $"#{cursor.Value}");
            }
            names.Reverse();
            return string.Join("/", names);
        }

        /// <summary>
        /// コンポーネントの型で絞る述語。スキーマがあれば型名を検証して派生型も拾い(例: LightComponent → DirectionalLightComponent)、
        /// 無ければ名前の一致だけ。<paramref name="type"/> が空なら常に true。未知の型名は引数エラー。
        /// </summary>
        public static Func<Entity, bool> TypeMatcher(string? type, EntityFactory? factory)
        {
            string? typeName = string.IsNullOrWhiteSpace(type) ? null : type.Trim();
            if (typeName == null)
            {
                return _ => true;
            }
            if (factory == null)
            {
                return entity => entity.Components.Any(c => string.Equals(c.Type.Name, typeName, StringComparison.Ordinal));
            }
            ZnClass typeClass = factory.Registry.FindClass(typeName)
                ?? throw new OperationException($"unknown component type '{typeName}'", OperationExitCode.InvalidArguments)
                    { Hint = "Component type names: the editor's Add Component menu or the reflection schema." };
            return entity => entity.Components.Any(c => factory.DerivesFrom(c.Type, typeClass.Name));
        }

        /// <summary>名前の部分一致(大文字小文字を区別しない)。<paramref name="text"/> が空なら常に true。</summary>
        public static Func<Entity, bool> NameContains(string? text) =>
            string.IsNullOrEmpty(text) ? _ => true : entity => entity.Name.Contains(text, StringComparison.OrdinalIgnoreCase);

        /// <summary>
        /// 検索語で名前を絞る述語: <c>*</c> / <c>?</c> を含めば名前全体に対する glob(<c>*</c> = 任意の文字列、<c>?</c> = 1 文字)、
        /// 含まなければ部分一致。どちらも大文字小文字を区別しない。
        /// </summary>
        public static Func<Entity, bool> NameQuery(string query)
        {
            if (query.IndexOfAny(['*', '?']) < 0)
            {
                return NameContains(query);
            }
            string pattern = "^" + Regex.Escape(query).Replace(@"\*", ".*", StringComparison.Ordinal).Replace(@"\?", ".", StringComparison.Ordinal) + @"\z";
            var regex = new Regex(pattern, RegexOptions.IgnoreCase | RegexOptions.CultureInvariant | RegexOptions.Singleline, TimeSpan.FromSeconds(1));
            return entity => regex.IsMatch(entity.Name);
        }

        /// <summary>
        /// <c>--entity</c> / <c>--in</c> の <c>object</c> を起点のエンティティに解決する(<see cref="ObjectPath"/>)。空なら null(= ルートから)。
        /// コンポーネントやフィールドを指していれば引数エラー。
        /// </summary>
        public static Entity? ResolveStart(EntityDocument document, TypeRegistry? registry, string? path, string optionName)
        {
            if (string.IsNullOrWhiteSpace(path))
            {
                return null;
            }
            return ObjectPath.Resolve(document, registry, path) switch
            {
                EntityTarget entity => entity.Entity,
                AssetTarget => null,
                ObjectTarget other => throw new OperationException($"{optionName} must name an entity, but '{path}' is {Describe(other)}", OperationExitCode.InvalidArguments)
                    { Hint = "Use e<id> or a name path (Root/Lamp); drop the component / field part." },
            };
        }

        private static string Describe(ObjectTarget target) => target switch
        {
            ComponentTarget => "a component",
            FieldTarget => "a component field",
            AssetFieldTarget => "a field of the asset",
            _ => "not an entity",
        };

        /// <summary>エンティティの説明(<c>entity.describe</c> / <c>assets.describe</c> のエンティティ): 名前・経路・親・子・コンポーネント。</summary>
        public static EntityDescription Describe(EntityDocument document, Entity entity) =>
            new($"e{entity.Id.Value}", (long)entity.Id.Value, entity.Name, PathOf(document, entity), (long)document.Index.ParentOf(entity.Id).Value,
                entity.DerivedFrom != null,
                entity.Children.Select(c => new EntityRef($"e{c.Id.Value}", (long)c.Id.Value, c.Name)).ToArray(),
                entity.Components.Select(c => new ComponentRef($"e{entity.Id.Value}/c{c.Id.Value}", (long)c.Id.Value, c.Type.Name)).ToArray());

        /// <summary>コンポーネントの値を JSON に(<c>--components</c>)。書き出せない値は null。</summary>
        public static JsonNode? ToNode(ComponentInstance component)
        {
            try
            {
                return JsonNode.Parse(PropertyValueJson.Export(component.Values));
            }
            catch (Exception ex) when (ex is System.Text.Json.JsonException or InvalidOperationException)
            {
                return null;
            }
        }
    }
}
