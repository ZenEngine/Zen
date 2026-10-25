using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen world list-entities [asset] [--entity OBJECT] [--depth N] [--name S] [--type T] [--components] [--max-entities N]</c> —
    /// World(レベル)のエンティティの木を読む(Docs/Design/Operations.md §6f.4。C# の `Entity.Children`)。引数と応答は `level.entity.list` を
    /// 引き継ぎ、`[asset]` を省略すると開いている World を読み、`--entity` は `object` の形(§6f.2)で受ける。何も書かない。
    /// </summary>
    // 読み取りだが文書(開いているレベル。無ければ開く)を扱うのでメインスレッド(Operations.md §6f.3: 文書を読むものは同じスレッドで読む)。
    [Operation("world.list-entities", Description = "List the entities of a World (a level) as a tree: id, name, parent, path, components (values with --components). [asset] omitted = the World open in the editor core; a level path opens that level first (the editor switches to it). The ids (e<id>) and name paths are the `object` other ops take",
        Target = OperationTarget.Headless, ReadOnly = true, Affinity = ThreadAffinity.Main, TimeoutSeconds = 60)]
    public sealed record WorldListEntitiesRequest : IOperationRequest<WorldListEntitiesResponse>
    {
        [Argument(Description = "Virtual path of the level (e.g. /Game/Sponza/PL_Sponza). Omit for the open World", Optional = true)]
        public string? Asset { get; init; }

        [Option("entity", Description = "Start from this entity (it and its descendants) instead of the roots: e<id> or a name path (Root/Lamp)")]
        public string? Entity { get; init; }

        [Option("depth", Description = "Maximum depth below the roots / --entity (0 = unlimited, default)")]
        public int Depth { get; init; }

        [Option("name", Description = "Only entities whose name contains this text (case-insensitive)")]
        public string? Name { get; init; }

        [Option("type", Description = "Only entities that have a component of this type or a type derived from it (e.g. LightComponent)")]
        public string? Type { get; init; }

        [Option("components", Description = "Include component values (JSON, the same form assets set / level set accept)")]
        public bool Components { get; init; }

        [Option("max-entities", Description = "Stop after this many listed entities and set truncated (default 5000)")]
        public int MaxEntities { get; init; } = 5000;
    }

    /// <summary>
    /// <see cref="EntityCount"/> = 文書の全エンティティ数、<see cref="Entities"/> = 条件に合ったもの(深さ優先・兄弟順)。
    /// <see cref="Filtered"/> = 名前・型で絞った(一覧は親子が飛ぶので、表示は字下げでなく経路)。<see cref="SwitchedLevel"/> = この op のために
    /// 開いている World を切り替えた(エディタでは表示中のレベルが変わる)。
    /// </summary>
    public sealed record WorldListEntitiesResponse(
        string Asset, int EntityCount, bool Truncated, bool Filtered, bool SwitchedLevel, string Host, IReadOnlyList<LevelEntityEntry> Entities) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string>
                {
                    $"{Asset}: {Entities.Count} of {EntityCount} entities{(Truncated ? " [truncated]" : string.Empty)}"
                        + $"{(SwitchedLevel ? " [opened]" : string.Empty)} [{Host}]",
                };
                foreach (LevelEntityEntry e in Entities)
                {
                    string components = string.Join(", ", e.Components.Select(c => $"{c.Type}#{c.Id}"));
                    string indent = Filtered ? "  " : new string(' ', 2 + e.Depth * 2);
                    lines.Add($"{indent}{(Filtered ? e.Path : e.Name)} e{e.Id}{(e.Derived ? " (prefab)" : string.Empty)} [{components}]");
                    foreach (ComponentDto c in e.Components)
                    {
                        if (c.Values != null)
                        {
                            lines.Add($"{indent}    {c.Type}#{c.Id}: {c.Values.ToJsonString()}");
                        }
                    }
                }
                return string.Join(System.Environment.NewLine, lines);
            }
        }
    }

    /// <summary>
    /// <c>zen world find-entity [asset] &lt;query&gt; [--type T] [--in OBJECT] [--max N]</c> — 名前・型・部分木で探し、一致した個体の
    /// id・名前・経路・コンポーネントの型だけを返す(C# の `World.Find(name)`。Docs/Design/Operations.md §6f.4)。`assets.find` の World 版。
    /// 一覧(<c>world.list-entities</c>)より軽く、結果の <see cref="FoundEntity.Object"/> はそのまま他の op の `object` に使える。何も書かない。
    /// </summary>
    [Operation("world.find-entity", Description = "Find entities of a World (a level) by name (a case-insensitive substring, or a glob with * and ? that must match the whole name; * = all), optionally only those with a component type (derived types included) and only inside a subtree. Returns just id (as the `object` e<id>), name, path and component types. [asset] omitted = the open World",
        Target = OperationTarget.Headless, ReadOnly = true, Affinity = ThreadAffinity.Main, TimeoutSeconds = 60)]
    public sealed record WorldFindEntityRequest : IOperationRequest<WorldFindEntityResponse>
    {
        [Argument(Description = "Virtual path of the level (e.g. /Game/Sponza/PL_Sponza). Omit for the open World", Optional = true)]
        public string? Asset { get; init; }

        [Argument(Description = "Name to find: a case-insensitive substring, or a glob (* = any text, ? = one character) matched against the whole name (* = every entity)")]
        public string Query { get; init; } = string.Empty;

        [Option("type", Description = "Only entities that have a component of this type or a type derived from it (e.g. LightComponent)")]
        public string? Type { get; init; }

        [Option("in", Description = "Only this entity and its descendants: e<id> or a name path (Root/Lamp)")]
        public string? In { get; init; }

        [Option("max", Description = "Stop after this many matches and set truncated (default 100)")]
        public int Max { get; init; } = 100;
    }

    /// <summary>一致した 1 個体。<see cref="Object"/> = 他の op に渡す `object`(`e&lt;id&gt;`)、<see cref="Path"/> = ルートからの名前の経路。</summary>
    public sealed record FoundEntity(string Object, long Id, string Name, string Path, IReadOnlyList<string> Components);

    /// <summary><see cref="Total"/> = 一致した数(上限で打ち切っても数える)、<see cref="Entities"/> = 先頭から <c>--max</c> 件(深さ優先・兄弟順)。</summary>
    public sealed record WorldFindEntityResponse(
        string Asset, int Total, bool Truncated, bool SwitchedLevel, string Host, IReadOnlyList<FoundEntity> Entities) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string>(Entities.Count + 1)
                {
                    $"{Asset}: {Entities.Count} of {Total} matches{(Truncated ? " [truncated]" : string.Empty)}"
                        + $"{(SwitchedLevel ? " [opened]" : string.Empty)} [{Host}]",
                };
                foreach (FoundEntity e in Entities)
                {
                    lines.Add($"  {e.Object,-8} {e.Path}  [{string.Join(", ", e.Components)}]");
                }
                return string.Join(System.Environment.NewLine, lines);
            }
        }
    }

    /// <summary>エンティティ・コンポーネントへの参照(<see cref="Object"/> = 正規形。そのまま他の op の `object` に使える)。</summary>
    public sealed record EntityRef(string Object, long Id, string Name);

    public sealed record ComponentRef(string Object, long Id, string Type);

    /// <summary>
    /// エンティティの説明(C# の `Entity.Name` / `Parent` / `Children` / `GetComponent`)。<see cref="Parent"/> = 0 はルート、
    /// <see cref="Derived"/> = 何かが生成した個体(配置された Prefab の中身)。
    /// </summary>
    public sealed record EntityDescription(
        string Object, long Id, string Name, string Path, long Parent, bool Derived, IReadOnlyList<EntityRef> Children, IReadOnlyList<ComponentRef> Components);

    /// <summary>
    /// <c>zen entity describe [asset] &lt;object&gt;</c> — エンティティの名前・親・子・コンポーネント(Docs/Design/Operations.md §6f.4)。
    /// <c>assets.describe</c> の対象がエンティティのときと同じ中身。`[asset]` 省略 = 開いている World。
    /// </summary>
    [Operation("entity.describe", Description = "Describe one entity of a World: name, name path, parent, children and components (type and id). object: e<id> or a name path (Root/Lamp). [asset] omitted = the World open in the editor core. The same as assets.describe pointed at an entity",
        Target = OperationTarget.Headless, ReadOnly = true, Affinity = ThreadAffinity.Main, TimeoutSeconds = 60)]
    public sealed record EntityDescribeRequest : IOperationRequest<EntityDescribeResponse>
    {
        [Argument(Description = "Virtual path of the level. Omit for the open World", Optional = true)]
        public string? Asset { get; init; }

        [Argument(Description = "The entity: e<id> or a name path from the roots (Root/Lamp)")]
        public string Object { get; init; } = string.Empty;
    }

    public sealed record EntityDescribeResponse(string Asset, EntityDescription Entity, bool SwitchedLevel, string Host) : IHasSummary
    {
        public string Summary
        {
            get
            {
                EntityDescription e = Entity;
                var lines = new List<string>
                {
                    $"{Asset}: {e.Name} {e.Object}  path {e.Path}  parent {(e.Parent == 0 ? "-" : "e" + e.Parent)}{(e.Derived ? " (derived)" : string.Empty)}{(SwitchedLevel ? " [opened]" : string.Empty)} [{Host}]",
                    $"  children: {(e.Children.Count == 0 ? "-" : string.Join(", ", e.Children.Select(c => $"{c.Name} {c.Object}")))}",
                    $"  components: {(e.Components.Count == 0 ? "-" : string.Join(", ", e.Components.Select(c => $"{c.Type} {c.Object}")))}",
                };
                return string.Join("\n", lines);
            }
        }
    }
}
