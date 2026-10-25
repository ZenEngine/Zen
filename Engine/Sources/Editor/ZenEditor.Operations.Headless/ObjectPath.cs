using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.RegularExpressions;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// <c>object</c>(アセットの中の場所。Operations.md §6f.2)が指す先。<see cref="Canonical"/> = 明示の形(応答・<c>change</c> に載せる。
    /// そのまま入れ直すと同じ対象に解決する)。
    /// </summary>
    public abstract record ObjectTarget(string Canonical);

    /// <summary>アセット本体(<c>object</c> が空)。</summary>
    public sealed record AssetTarget() : ObjectTarget(string.Empty);

    /// <summary>
    /// アセット本体のフィールドの経路(<c>fields/…</c>。<see cref="Segments"/> は <c>fields/</c> より後)。本体の型ごとの読み手が
    /// <see cref="ObjectPath.ResolveFields"/> で宣言と値に解決する(本体のスキーマは型ごとに違うので、ここでは経路のまま)。
    /// </summary>
    public sealed record AssetFieldTarget(IReadOnlyList<string> Segments) : ObjectTarget("fields/" + string.Join("/", Segments));

    /// <summary>
    /// フィールドの経路を宣言と値に解決した結果。<see cref="Dotted"/> = <see cref="PropertyValuePatch"/> と同じ `.` 区切り(配列の要素は `name[n]`)、
    /// <see cref="Leaf"/> = その宣言(配列の要素なら配列のフィールド。範囲・読み取り専用はこれで見る)、<see cref="Type"/> = 指した値の型
    /// (配列の要素ならその要素の型)、<see cref="Value"/> = 今の値(無ければ null = 既定値のまま)、<see cref="Segments"/> = 正規形のセグメント
    /// (宣言どおりの名前 + 添字。<see cref="ObjectPath.ValueAt"/> に渡す)。
    /// </summary>
    public sealed record FieldPath(string Dotted, Property Leaf, ZnTypeRef Type, PropertyValue? Value, IReadOnlyList<string> Segments)
    {
        public string Canonical => string.Join("/", Segments);
    }

    /// <summary>エンティティ。</summary>
    public sealed record EntityTarget(Entity Entity) : ObjectTarget($"e{Entity.Id.Value}");

    /// <summary>エンティティのコンポーネント。</summary>
    public sealed record ComponentTarget(Entity Entity, ComponentInstance Component) : ObjectTarget($"e{Entity.Id.Value}/c{Component.Id.Value}");

    /// <summary>コンポーネントの中のフィールド(<see cref="Field"/> に経路・宣言・型・今の値)。</summary>
    public sealed record FieldTarget(Entity Entity, ComponentInstance Component, FieldPath Field)
        : ObjectTarget($"e{Entity.Id.Value}/c{Component.Id.Value}/fields/{Field.Canonical}")
    {
        /// <summary><see cref="FieldPath.Dotted"/>。</summary>
        public string Path => Field.Dotted;

        public Property Leaf => Field.Leaf;

        public ZnTypeRef Type => Field.Type;

        public PropertyValue? Value => Field.Value;
    }

    /// <summary>
    /// <c>object</c> の文字列を文書の上で解決する(Operations.md §6f.2)。明示の形(<c>e12/c3/fields/_rotation/_x</c>、<c>names/Root/Turret</c>)と
    /// 省略形(<c>type/</c> / <c>fields/</c> / <c>names/</c> を省く)を受け、省略形が 2 つ以上に解釈できるときは失敗して明示の形を hint で返す。
    /// 失敗はすべて <see cref="OperationException"/>(引数エラー)。黙ってどちらかに倒さない。
    /// </summary>
    public static class ObjectPath
    {
        // 末尾は `\z`(`$` は末尾の改行の手前にも一致し、"e7\n" が e7 に化ける)。数の解釈も空白・符号を許さない NumberStyles.None。
        private static readonly Regex EntityIdForm = new(@"^e[0-9]+\z", RegexOptions.CultureInvariant);
        private static readonly Regex ComponentIdForm = new(@"^c[0-9]+\z", RegexOptions.CultureInvariant);
        private static readonly Regex FieldSegmentForm = new(@"^([A-Za-z_][A-Za-z0-9_]*)(?:\[([0-9]+)\])?\z", RegexOptions.CultureInvariant);

        /// <summary>
        /// 解決する。<paramref name="path"/> が空ならアセット本体。<paramref name="assetFields"/> = 本体のフィールド名(省略形で「フィールド名 → ルートの
        /// エンティティ名」の順に試すため。null = 本体にフィールドは無い)。<paramref name="registry"/> はフィールドの経路にだけ要る(null で
        /// <c>fields/</c> を指すと失敗)。<paramref name="document"/> が null = エンティティの木を持たない(持てない)アセット: 本体と
        /// <c>fields/</c> だけを受け、エンティティを指す形は <paramref name="noEntities"/>(理由。null なら「エンティティが無い」)で引数エラー。
        /// </summary>
        public static ObjectTarget Resolve(EntityDocument? document, TypeRegistry? registry, string? path, IReadOnlyCollection<string>? assetFields = null,
            string? noEntities = null)
        {
            if (string.IsNullOrEmpty(path))
            {
                return new AssetTarget();
            }
            string[] segments = path.Split('/');
            if (segments.Any(string.IsNullOrEmpty))
            {
                throw Invalid($"'{path}': empty segment (segments are separated by a single '/')", "Use e<n>, e<n>/c<n>, e<n>/type/<Type>, names/<Name>/<Name>, fields/<Field>.");
            }
            IReadOnlyList<Entity> roots = document?.Asset.Entities ?? [];

            int i;
            Entity current;
            string first = segments[0];
            if (EntityIdForm.IsMatch(first))
            {
                current = document != null ? RequireEntity(document, first) : throw NoEntities(path, noEntities);
                i = 1;
            }
            else if (first == "names")
            {
                (current, i) = document != null ? NamePath(roots, segments, 1, "the level roots") : throw NoEntities(path, noEntities);
            }
            else if (first == "fields")
            {
                return segments.Length > 1
                    ? new AssetFieldTarget(segments.Skip(1).ToArray())
                    : throw Invalid("'fields' needs a field name after it", "Use fields/<Field> for a field of the asset itself.");
            }
            else if (first == "type" || ComponentIdForm.IsMatch(first))
            {
                throw Invalid($"'{first}' needs an entity before it", "Use e<n>/type/<Type> or e<n>/c<n>.");
            }
            else
            {
                // フィールド名の判定は添字 `[n]` を除いた名前で(`items[0]` = `fields/items[0]` の省略形)。
                Match fieldForm = FieldSegmentForm.Match(first);
                bool isField = fieldForm.Success && assetFields?.Contains(fieldForm.Groups[1].Value) == true;
                Entity[] named = roots.Where(e => e.Name == first).ToArray();
                if (isField && named.Length > 0)
                {
                    throw Invalid($"'{first}' is both a field of the asset and a root entity name",
                        $"Use fields/{first} for the field or {Alternatives(named)} for the entity.");
                }
                if (isField)
                {
                    return new AssetFieldTarget(segments);
                }
                if (document == null)
                {
                    // 木の無いアセットでは、フィールド名の形の語はフィールドとして解決させる(無ければ「unknown field (known: …)」= 一番役に立つ失敗)。
                    return fieldForm.Success ? new AssetFieldTarget(segments) : throw NoEntities(path, noEntities, assetFields);
                }
                current = Single(named, first, "root entity", $"root entities: {Names(roots)}", "names/" + first);
                i = 1;
            }

            ComponentInstance? component = null;
            while (i < segments.Length && component == null)
            {
                string segment = segments[i];
                if (ComponentIdForm.IsMatch(segment))
                {
                    component = RequireComponent(current, segment);
                    i++;
                }
                else if (segment == "type")
                {
                    if (i + 1 >= segments.Length)
                    {
                        throw Invalid("'type' needs a component type name after it", $"Components of {Describe(current)}: {ComponentLabels(current)}.");
                    }
                    component = ByType(current, segments[i + 1]);
                    i += 2;
                }
                else if (segment == "names")
                {
                    (current, i) = NamePath(current.Children, segments, i + 1, Describe(current));
                }
                else if (segment == "fields")
                {
                    throw Invalid($"{Describe(current)} has no fields of its own; fields belong to a component",
                        $"Use e{current.Id.Value}/type/<Type>/fields/<Field> or e{current.Id.Value}/c<n>/fields/<Field> (components: {ComponentLabels(current)}).");
                }
                else if (EntityIdForm.IsMatch(segment))
                {
                    throw Invalid($"'{segment}' cannot follow an entity (an entity id always starts the path)", $"Use {segment} on its own, or names/<Name> for a child of {Describe(current)}.");
                }
                else
                {
                    // 省略形: コンポーネントの型名 → 子の名前の順。両方に当たれば失敗。
                    ComponentInstance[] byType = current.Components.Where(c => c.Type.Name == segment).ToArray();
                    Entity[] byName = current.Children.Where(e => e.Name == segment).ToArray();
                    if (byType.Length > 0 && byName.Length > 0)
                    {
                        throw Invalid($"'{segment}' is both a component type and a child name on {Describe(current)}",
                            $"Use e{current.Id.Value}/type/{segment} for the component or e{current.Id.Value}/names/{segment} for the child.");
                    }
                    if (byType.Length > 0)
                    {
                        component = SingleComponent(byType, current, segment);
                        i++;
                    }
                    else
                    {
                        current = Single(byName, segment, $"child of {Describe(current)}",
                            $"children: {Names(current.Children)}; components: {ComponentLabels(current)}", $"e{current.Id.Value}/names/{segment}");
                        i++;
                    }
                }
            }
            if (component == null)
            {
                return new EntityTarget(current);
            }
            if (i >= segments.Length)
            {
                return new ComponentTarget(current, component);
            }

            string next = segments[i];
            if (next == "fields")
            {
                i++;
                if (i >= segments.Length)
                {
                    throw Invalid("'fields' needs a field name after it", $"Fields of {component.Type.Name}: {FieldNames(registry, component)}.");
                }
            }
            else if (next is "type" or "names" || EntityIdForm.IsMatch(next) || ComponentIdForm.IsMatch(next))
            {
                throw Invalid($"'{next}' cannot follow a component (only fields can)", $"Use e{current.Id.Value}/c{component.Id.Value}/fields/<Field>.");
            }
            if (registry == null)
            {
                throw new OperationException("The reflection schema is not loaded, so fields cannot be resolved.") { Hint = SchemaHint.Missing };
            }
            return new FieldTarget(current, component, ResolveFields(registry, registry.GetAllFields(component.Type), component.Values, segments.Skip(i).ToArray()));
        }

        private static OperationException NoEntities(string path, string? reason, IReadOnlyCollection<string>? assetFields = null)
        {
            string fields = assetFields is { Count: > 0 } ? $" (fields: {string.Join(", ", assetFields)})" : string.Empty;
            return Invalid($"'{path}': {reason ?? "this asset has no entities"}", $"Use fields/<Field> for a field of the asset itself{fields}.");
        }

        private static (Entity Entity, int Next) NamePath(IReadOnlyList<Entity> scope, string[] segments, int start, string scopeLabel)
        {
            Entity? current = null;
            int i = start;
            for (; i < segments.Length; i++)
            {
                string segment = segments[i];
                if (IsReserved(segment))
                {
                    break; // 名前の経路はここで終わり、予約語の意味に切り替わる
                }
                Entity[] matches = scope.Where(e => e.Name == segment).ToArray();
                string where = current == null ? scopeLabel : Describe(current);
                current = Single(matches, segment, $"entity under {where}", $"names under {where}: {Names(scope)}", null);
                scope = current.Children;
            }
            if (current == null)
            {
                throw Invalid("'names' needs an entity name after it", "Use names/<Name>/<Name> from the roots (or e<n> for an entity whose name contains '/').");
            }
            return (current, i);
        }

        /// <summary>
        /// フィールドの経路(<c>fields/</c> より後のセグメント)を、宣言の列 <paramref name="fields"/> と値 <paramref name="root"/> の上で解決する。
        /// 構造体は中へ、配列の要素は <c>name[n]</c>(添字は今の値の範囲で検査)。名前の照合は <see cref="Property.MatchesName"/>(旧名も)。
        /// 失敗は引数エラー。本体のフィールド(<see cref="AssetFieldTarget"/>)とコンポーネントのフィールドで同じ規則。
        /// </summary>
        public static FieldPath ResolveFields(TypeRegistry registry, IReadOnlyList<Property> fields, PropertyValue? root, IReadOnlyList<string> segments)
        {
            if (segments.Count == 0)
            {
                throw Invalid("'fields' needs a field name after it", $"Fields: {string.Join(", ", fields.Select(f => f.Name))}.");
            }
            IReadOnlyList<Property>? current = fields;
            PropertyValue? value = root;
            ZnTypeRef? type = null;
            Property? leaf = null;
            var dotted = new List<string>();
            var canonical = new List<string>();
            for (int i = 0; i < segments.Count; i++)
            {
                string segment = segments[i];
                Match form = FieldSegmentForm.Match(segment);
                if (!form.Success)
                {
                    throw Invalid($"'{segment}': not a field name (identifier, optionally followed by one index like items[0])", null);
                }
                string name = form.Groups[1].Value;
                string at = dotted.Count == 0 ? name : string.Join(".", dotted) + "." + name;
                if (current == null)
                {
                    throw Invalid($"{string.Join(".", dotted)} is not a struct, so '{name}' cannot be inside it", null);
                }
                Property? property = current.FirstOrDefault(f => f.MatchesName(name));
                if (property == null)
                {
                    throw Invalid($"{at}: unknown field (known: {string.Join(", ", current.Select(f => f.Name))})", null);
                }
                leaf = property;
                type = property.Type;
                value = (value as StructValue)?.Field(property.Name);
                string canonicalSegment = property.Name;
                if (form.Groups[2].Success)
                {
                    if (!type.IsContainer || type.Element == null)
                    {
                        throw Invalid($"{at}: not an array, so it has no index", null);
                    }
                    int count = (value as ArrayValue)?.Items.Count ?? 0;
                    if (!int.TryParse(form.Groups[2].Value, NumberStyles.None, CultureInfo.InvariantCulture, out int index) || index >= count)
                    {
                        throw Invalid($"{at}[{form.Groups[2].Value}]: index out of range (the array has {count} items)", null);
                    }
                    value = ((ArrayValue)value!).Items[index];
                    type = type.Element;
                    canonicalSegment = $"{property.Name}[{index}]";
                }
                dotted.Add(canonicalSegment);
                canonical.Add(canonicalSegment);
                current = type.Kind == TypeKind.Struct && type.StructId is { } structId && registry.Find(structId) is ZnStruct nested
                    ? nested.Fields
                    : null;
                if (i + 1 < segments.Count && current == null)
                {
                    throw Invalid($"{string.Join(".", dotted)} is not a struct, so the path ends there", null);
                }
            }
            return new FieldPath(string.Join(".", dotted), leaf!, type!, value, canonical);
        }

        /// <summary>
        /// 正規形のセグメント(<see cref="FieldPath.Segments"/>)で値を辿る(既定値の <see cref="StructValue"/> から同じ場所を引くため)。
        /// 途中が無い・添字が範囲外なら null(検査は <see cref="ResolveFields"/> が済ませている)。
        /// </summary>
        public static PropertyValue? ValueAt(PropertyValue? root, IReadOnlyList<string> segments)
        {
            PropertyValue? value = root;
            foreach (string segment in segments)
            {
                Match form = FieldSegmentForm.Match(segment);
                if (!form.Success)
                {
                    return null;
                }
                value = (value as StructValue)?.Field(form.Groups[1].Value);
                if (form.Groups[2].Success)
                {
                    int index = int.Parse(form.Groups[2].Value, NumberStyles.None, CultureInfo.InvariantCulture);
                    value = value is ArrayValue array && index < array.Items.Count ? array.Items[index] : null;
                }
            }
            return value;
        }

        private static bool IsReserved(string segment) =>
            segment is "type" or "fields" or "names" || EntityIdForm.IsMatch(segment) || ComponentIdForm.IsMatch(segment);

        private static Entity RequireEntity(EntityDocument document, string idForm)
        {
            ulong id = ParseId(idForm);
            return document.Index.TryGetEntity(new EntityId(id), out Entity entity)
                ? entity
                : throw Invalid($"Entity {id} not found", "Entity ids: `zen world list-entities <asset>` (or names/<Name> to find it by name).");
        }

        private static ComponentInstance RequireComponent(Entity entity, string idForm)
        {
            ulong id = ParseId(idForm);
            return entity.Components.FirstOrDefault(c => c.Id.Value == id)
                ?? throw Invalid($"Component {id} is not on {Describe(entity)} (components: {ComponentLabels(entity)})", null);
        }

        /// <summary>`e123` / `c123` の数。桁が多すぎて 64 ビットに入らなければ引数エラー(例外を漏らさない)。</summary>
        private static ulong ParseId(string idForm) =>
            ulong.TryParse(idForm.AsSpan(1), NumberStyles.None, CultureInfo.InvariantCulture, out ulong id)
                ? id
                : throw Invalid($"'{idForm}': the id is out of range", null);

        private static ComponentInstance ByType(Entity entity, string typeName)
        {
            ComponentInstance[] matches = entity.Components.Where(c => c.Type.Name == typeName).ToArray();
            if (matches.Length == 0)
            {
                throw Invalid($"No {typeName} on {Describe(entity)} (components: {ComponentLabels(entity)})", null);
            }
            return SingleComponent(matches, entity, typeName);
        }

        private static ComponentInstance SingleComponent(ComponentInstance[] matches, Entity entity, string typeName) =>
            matches.Length == 1
                ? matches[0]
                : throw Invalid($"{Describe(entity)} has {matches.Length} components of type {typeName}",
                    $"Pass the component id: {string.Join(" | ", matches.Select(c => $"e{entity.Id.Value}/c{c.Id.Value}"))}.");

        private static Entity Single(Entity[] matches, string name, string what, string available, string? explicitForm) =>
            matches.Length switch
            {
                1 => matches[0],
                0 => throw Invalid($"No {what} named '{name}' ({available})", explicitForm == null ? null : $"Explicit form: {explicitForm}."),
                _ => throw Invalid($"{matches.Length} entities named '{name}' ({what})", $"Pass the entity id: {Alternatives(matches)}."),
            };

        private static OperationException Invalid(string message, string? hint) =>
            new(message, OperationExitCode.InvalidArguments) { Hint = hint };

        private static string Describe(Entity entity) => $"entity {entity.Name}#{entity.Id.Value}";
        private static string Alternatives(IEnumerable<Entity> entities) => string.Join(" | ", entities.Select(e => $"e{e.Id.Value}"));
        private static string Names(IEnumerable<Entity> entities) => string.Join(", ", entities.Select(e => $"{e.Name}#{e.Id.Value}"));
        private static string ComponentLabels(Entity entity) => string.Join(", ", entity.Components.Select(c => $"{c.Type.Name}#{c.Id.Value}"));
        private static string FieldNames(TypeRegistry? registry, ComponentInstance component) =>
            registry == null ? "(schema not loaded)" : string.Join(", ", registry.GetAllFields(component.Type).Select(f => f.Name));
    }
}
