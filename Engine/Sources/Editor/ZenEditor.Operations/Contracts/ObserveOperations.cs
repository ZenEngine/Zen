using System;
using System.Collections.Generic;
using System.Text.Json.Nodes;

namespace ZenEditor.Operations.Contracts
{
    //--- 観察系(読み取り専用)。エージェントの「観察 → 行動 → 検証」ループの観察部。ハンドラは ZenEditor.Operations.Editor。---

    /// <summary><c>zen log tail [--count N] [--min-level warning] [--source Runtime]</c> — Output Log の末尾。</summary>
    [Operation("log.tail", Description = "Return the most recent Output Log entries",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Any, TimeoutSeconds = 10)]
    public sealed record LogTailRequest : IOperationRequest<LogTailResponse>
    {
        [Option("count", Description = "Number of entries from the end (default 50, max 2000)")]
        public int Count { get; init; } = 50;

        [Option("min-level", Description = "Minimum level: trace|debug|info|warning|error|fatal")]
        public string? MinLevel { get; init; }

        [Option("source", Description = "Only entries from this source (Editor|Runtime|Python)")]
        public string? Source { get; init; }

        [Option("category", Description = "Only entries whose category contains this text")]
        public string? Category { get; init; }
    }

    public sealed record LogEntryDto(DateTime Time, string Level, string Category, string Source, string Message);

    public sealed record LogTailResponse(int Total, IReadOnlyList<LogEntryDto> Entries) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string>(Entries.Count + 1);
                foreach (LogEntryDto e in Entries)
                {
                    lines.Add($"[{e.Time:HH:mm:ss.fff}][{e.Source}][{e.Category}][{e.Level}] {e.Message}");
                }
                lines.Add($"({Entries.Count} of {Total} entries)");
                return string.Join(Environment.NewLine, lines);
            }
        }
    }

    /// <summary><c>zen assets find [query] [--type StaticMesh] [--limit N]</c> — 索引からアセットを検索。</summary>
    [Operation("assets.find", Description = "Search the asset index by path substring and/or type",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Any, TimeoutSeconds = 30)]
    public sealed record AssetsFindRequest : IOperationRequest<AssetsFindResponse>
    {
        [Argument(Description = "Case-insensitive substring of the virtual path (omit for all)", Optional = true)]
        public string Query { get; init; } = string.Empty;

        [Option("type", Description = "Asset type display name (e.g. \"Static Mesh\", Texture, Level, Prefab)")]
        public string? Type { get; init; }

        [Option("limit", Description = "Maximum results (default 100, max 5000)")]
        public int Limit { get; init; } = 100;
    }

    public sealed record AssetDto(string Path, string Id, string Type);

    public sealed record AssetsFindResponse(int Total, IReadOnlyList<AssetDto> Assets) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string>(Assets.Count + 1);
                foreach (AssetDto a in Assets)
                {
                    lines.Add($"{a.Type,-16} {a.Path}  ({a.Id})");
                }
                lines.Add($"({Assets.Count} of {Total} matches)");
                return string.Join(Environment.NewLine, lines);
            }
        }
    }

    /// <summary><c>zen scene dump [--depth N] [--entity ID] [--components]</c> — アクティブシーンのエンティティ階層。</summary>
    [Operation("scene.dump", Description = "Dump the active scene's entity hierarchy (optionally with component values)",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Main, TimeoutSeconds = 30)]
    public sealed record SceneDumpRequest : IOperationRequest<SceneDumpResponse>
    {
        [Option("depth", Description = "Maximum depth below the root/entity (default 3, 0 = unlimited)")]
        public int Depth { get; init; } = 3;

        [Option("entity", Description = "Start from this entity id instead of the scene roots")]
        public long? Entity { get; init; }

        [Option("components", Description = "Include component values (JSON)")]
        public bool Components { get; init; }

        [Option("max-entities", Description = "Stop after this many entities and set truncated (default 5000)")]
        public int MaxEntities { get; init; } = 5000;
    }

    public sealed record ComponentDto(long Id, string Type, JsonNode? Values);

    public sealed record EntityDto(long Id, string Name, int ComponentCount, IReadOnlyList<ComponentDto>? Components, IReadOnlyList<EntityDto> Children);

    public sealed record SceneDumpResponse(
        string? ScenePath, string SceneName, int EntityCount, bool Truncated, IReadOnlyList<EntityDto> Roots) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string> { $"{SceneName} ({ScenePath ?? "unsaved"}): {EntityCount} entities{(Truncated ? " [truncated]" : string.Empty)}" };
                foreach (EntityDto root in Roots)
                {
                    Append(root, 0);
                }
                return string.Join(Environment.NewLine, lines);

                void Append(EntityDto e, int indent)
                {
                    lines.Add($"{new string(' ', indent * 2)}{e.Name} #{e.Id} [{e.ComponentCount} comp]");
                    foreach (EntityDto c in e.Children)
                    {
                        Append(c, indent + 1);
                    }
                }
            }
        }
    }

    /// <summary><c>zen selection get</c> — 現在の選択(エンティティ id と名前)。</summary>
    [Operation("selection.get", Description = "Return the current editor selection",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Main, TimeoutSeconds = 10)]
    public sealed record SelectionGetRequest : IOperationRequest<SelectionGetResponse>;

    public sealed record SelectedItemDto(string Kind, long? EntityId, string Display);

    public sealed record SelectionGetResponse(IReadOnlyList<SelectedItemDto> Items) : IHasSummary
    {
        public string Summary => Items.Count == 0
            ? "(nothing selected)"
            : string.Join(Environment.NewLine, Items.ConvertToLines());
    }

    internal static class SelectionFormatting
    {
        public static IEnumerable<string> ConvertToLines(this IReadOnlyList<SelectedItemDto> items)
        {
            foreach (SelectedItemDto item in items)
            {
                yield return item.EntityId is { } id ? $"{item.Kind} #{id} {item.Display}" : $"{item.Kind} {item.Display}";
            }
        }
    }
}
