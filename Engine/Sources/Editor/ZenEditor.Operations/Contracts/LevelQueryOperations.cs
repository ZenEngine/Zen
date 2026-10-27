using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen level entity list &lt;level&gt; [--entity ID] [--depth N] [--name S] [--type T] [--components]</c> —
    /// レベルのエンティティ一覧(Docs/Design/SceneEditModel.md §5)。構造編集・<c>level.set</c> に渡す id を引くための読み取り口。
    /// Target = Headless: zen.exe はファイルを読み、エディタが生きていれば委譲され、そのレベルを開いていれば開いている文書
    /// (未保存の編集・Prefab の配置の派生個体を含む)を読む。何も書かない。
    /// </summary>
    // 読み取りだが文書(開いているレベル。無ければ開く)を扱うのでメインスレッド(Operations.md §6f.3: 文書を読むものは同じスレッドで読む)。
    [Operation("level.entity.list", Description = "List the entities of a level (id, name, parent, components) to find ids for level set / level entity / level component. Reads the open level document (opening the level first when it is not open)",
        Target = OperationTarget.Headless, ReadOnly = true, Affinity = ThreadAffinity.Main, TimeoutSeconds = 60)]
    public sealed record LevelEntityListRequest : IOperationRequest<LevelEntityListResponse>
    {
        [Argument(Description = "Virtual path of the level (e.g. /Game/Sponza/PL_Sponza)")]
        public string Level { get; init; } = string.Empty;

        [Option("entity", Description = "Start from this entity (it and its descendants) instead of the level roots")]
        public long? Entity { get; init; }

        [Option("depth", Description = "Maximum depth below the roots / --entity (0 = unlimited, default)")]
        public int Depth { get; init; }

        [Option("name", Description = "Only entities whose name contains this text (case-insensitive)")]
        public string? Name { get; init; }

        [Option("type", Description = "Only entities that have a component of this type or a type derived from it (e.g. LightComponent)")]
        public string? Type { get; init; }

        [Option("components", Description = "Include component values (JSON, the same form level set accepts)")]
        public bool Components { get; init; }

        [Option("max-entities", Description = "Stop after this many listed entities and set truncated (default 5000)")]
        public int MaxEntities { get; init; } = 5000;
    }

    /// <summary>一覧の 1 行。<see cref="Path"/> = ルートからの名前の経路(絞り込んだときに位置が分かるように)。</summary>
    public sealed record LevelEntityEntry(
        long Id, string Name, long Parent, int Depth, string Path, bool Derived, IReadOnlyList<ComponentDto> Components);

    /// <summary>
    /// <see cref="EntityCount"/> = 文書の全エンティティ数、<see cref="Entities"/> = 条件に合ったもの(深さ優先・兄弟順)。
    /// <see cref="PrefabInstancesHidden"/> = ファイルから読んだので Prefab の配置の派生個体が載っていない(エディタで開けば見える)。
    /// <see cref="Filtered"/> = 名前・型で絞った(一覧は親子が飛ぶので、表示は字下げでなく経路)。
    /// </summary>
    public sealed record LevelEntityListResponse(
        string Level, int EntityCount, bool Truncated, bool OpenInEditor, bool PrefabInstancesHidden, bool Filtered, string Host,
        IReadOnlyList<LevelEntityEntry> Entities) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string>
                {
                    $"{Level}: {Entities.Count} of {EntityCount} entities{(Truncated ? " [truncated]" : string.Empty)}"
                        + $"{(OpenInEditor ? " [open in editor]" : string.Empty)} [{Host}]",
                };
                if (PrefabInstancesHidden)
                {
                    lines.Add("  (prefab placements are not expanded when reading the file; open the level in the editor to see them)");
                }
                foreach (LevelEntityEntry e in Entities)
                {
                    string components = string.Join(", ", e.Components.Select(c => $"{c.Type}#{c.Id}"));
                    string indent = Filtered ? "  " : new string(' ', 2 + e.Depth * 2);
                    lines.Add($"{indent}{(Filtered ? e.Path : e.Name)} #{e.Id}{(e.Derived ? " (prefab)" : string.Empty)} [{components}]");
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
}
