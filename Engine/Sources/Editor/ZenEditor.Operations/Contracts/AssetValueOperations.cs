using System.Collections.Generic;
using System.Text.Json.Nodes;

namespace ZenEditor.Operations.Contracts
{
    // データ資産(ScriptData)の値の読み書き(Docs/Design/GameVerificationLoop.md §8・AgentOperations.md §8)。
    // 読みは headless(ファイル)。書きは「エディタが生きていればエディタが所有する」(EditorOwnsWrites = CLI が発見ファイルを見て委譲)。

    /// <summary><c>zen assets describe &lt;path&gt;</c> — 編集できる項目・型・制約・既定値・現在値。</summary>
    [Operation("assets.describe", Description = "Describe an editable data asset (ScriptData): its class and each field's type, constraints (min/max/units/choices), default and current value",
        Target = OperationTarget.Headless, ReadOnly = true, TimeoutSeconds = 30)]
    public sealed record AssetsDescribeRequest : IOperationRequest<AssetsDescribeResponse>
    {
        [Argument(Description = "Virtual path of the asset (e.g. /Game/Data/Weapons/Shooter)")]
        public string Path { get; init; } = string.Empty;
    }

    public sealed record AssetFieldDto(
        string Name, string Type, JsonNode? Default, JsonNode? Value, double? Min, double? Max, string? Units,
        IReadOnlyList<string>? Choices, string? AssetType, bool ReadOnly);

    public sealed record AssetsDescribeResponse(string Path, string Type, string Class, IReadOnlyList<AssetFieldDto> Fields) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string> { $"{Path}  ({Type}: {Class})" };
                foreach (AssetFieldDto f in Fields)
                {
                    string range = f.Min != null || f.Max != null ? $" [{f.Min?.ToString() ?? "-inf"}, {f.Max?.ToString() ?? "+inf"}]" : string.Empty;
                    string units = f.Units != null ? $" {f.Units}" : string.Empty;
                    string choices = f.Choices != null ? $" {{{string.Join("|", f.Choices)}}}" : string.Empty;
                    lines.Add($"  {f.Name,-24} {f.Type,-22} = {f.Value?.ToJsonString() ?? "null"}{units}{range}{choices}{(f.ReadOnly ? " (read-only)" : string.Empty)}  (default {f.Default?.ToJsonString() ?? "null"})");
                }
                return string.Join("\n", lines);
            }
        }
    }

    /// <summary><c>zen assets get &lt;path&gt; [field]</c> — 現在値(1 項目または全部)。</summary>
    [Operation("assets.get", Description = "Read the current value of one field (or all fields as a JSON object) of a data asset (ScriptData)",
        Target = OperationTarget.Headless, ReadOnly = true, TimeoutSeconds = 30)]
    public sealed record AssetsGetRequest : IOperationRequest<AssetsGetResponse>
    {
        [Argument(Description = "Virtual path of the asset")]
        public string Path { get; init; } = string.Empty;

        [Argument(Description = "Field name (omit for all fields)", Optional = true)]
        public string? Field { get; init; }
    }

    public sealed record AssetsGetResponse(string Path, string? Field, JsonNode? Value) : IHasSummary
    {
        public string Summary => Value?.ToJsonString(OperationSchema.JsonIndented) ?? "null";
    }

    /// <summary><c>zen assets set &lt;path&gt; &lt;json&gt; [--no-save] [--dry-run]</c> — 検証・変更・保存・再読込のどこまで完了したかを返す。</summary>
    [Operation("assets.set", Description = "Set field values of a data asset (ScriptData) from a JSON object; validates types/ranges/choices first, then applies, saves and reports how far it got (validated/applied/undo/saved/reloaded). Delegated to the running editor when one owns the project",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60, EditorOwnsWrites = true)]
    public sealed record AssetsSetRequest : IOperationRequest<AssetsSetResponse>
    {
        [Argument(Description = "Virtual path of the asset")]
        public string Path { get; init; } = string.Empty;

        [Argument(Description = "JSON object of field values, e.g. {\"Acceleration\": 14}")]
        public string Values { get; init; } = "{}";

        [Option("no-save", Description = "Apply in memory only (editor) / do not write the file (headless)")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    public sealed record AssetsSetStages(bool Validated, bool Applied, string Undo, bool Saved, string ReloadedEditor, string ReloadedRuntime);

    public sealed record AssetsSetResponse(
        string Path, AssetsSetStages Stages, IReadOnlyList<string> Errors, OperationChange? Change, string Host) : IHasSummary, IHasChange
    {
        public string Summary
        {
            get
            {
                if (Errors.Count > 0)
                {
                    return "validation failed:\n  " + string.Join("\n  ", Errors);
                }
                var lines = new List<string>
                {
                    $"{Path}: validated={Stages.Validated} applied={Stages.Applied} undo={Stages.Undo} saved={Stages.Saved} reloaded(editor={Stages.ReloadedEditor}, runtime={Stages.ReloadedRuntime}) [{Host}]",
                };
                if (Change != null)
                {
                    foreach (OperationChangeEntry entry in Change.Affected)
                    {
                        foreach (KeyValuePair<string, OperationFieldChange> f in entry.Fields)
                        {
                            lines.Add($"  {f.Key}: {f.Value.Before} -> {f.Value.After}");
                        }
                    }
                }
                return string.Join("\n", lines);
            }
        }
    }
}
