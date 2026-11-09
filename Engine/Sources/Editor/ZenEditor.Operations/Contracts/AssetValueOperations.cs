using System.Collections.Generic;
using System.Linq;
using System.Text.Json.Nodes;

namespace ZenEditor.Operations.Contracts
{
    // アセットの値の読み書き(Docs/Design/Operations.md §6f。読みは段 2 で全アセット型 + `object`、書き(assets.set)は段 3 まで ScriptData 限定)。
    // 書きは「エディタが生きていればエディタが所有する」(EditorOwnsWrites = CLI が発見ファイルを見て委譲)。

    /// <summary>
    /// <c>zen assets describe &lt;asset&gt; [object]</c> — アセット本体、またはその中の 1 つ(<c>object</c>。§6f.2)の型と項目(型・制約・既定値・今の値)。
    /// 項目の集合は詳細パネルと同じ(ScriptData = スクリプトのスキーマ、他 = public 読み書きプロパティ)。対象がエンティティなら名前・親・子・コンポーネント。
    /// </summary>
    // 読み取りだが文書・共有実体を読むのでメインスレッド(Operations.md §6f.3)。
    [Operation("assets.describe", Description = "Describe an asset or an object inside it: its type and each editable field's type, constraints (min/max/units/choices), default and current value (the same fields as the editor's details panel). object: omit for the asset itself, fields/<Field> for one of its fields; in a level e<id> or a name path (Root/Lamp) for an entity (name, parent, children, components), e<id>/c<id> or e<id>/type/<Type> for a component, and .../fields/<Field> for a field of it",
        Target = OperationTarget.Headless, ReadOnly = true, Affinity = ThreadAffinity.Main, TimeoutSeconds = 60)]
    public sealed record AssetsDescribeRequest : IOperationRequest<AssetsDescribeResponse>
    {
        [Argument(Description = "Virtual path of the asset (e.g. /Game/Data/Weapons/Shooter, /Game/Sponza/PL_Sponza)")]
        public string Path { get; init; } = string.Empty;

        [Argument(Description = "Object inside the asset (omit for the asset itself): fields/<Field>, e<id>, Root/Lamp, e<id>/type/<Type>, e<id>/c<id>/fields/<Field>", Optional = true)]
        public string? Object { get; init; }
    }

    public sealed record AssetFieldDto(
        string Name, string Type, JsonNode? Default, JsonNode? Value, double? Min, double? Max, string? Units,
        IReadOnlyList<string>? Choices, string? AssetType, bool ReadOnly);

    /// <summary>
    /// <see cref="Object"/> = 正規形(そのまま入れ直せる)、<see cref="Kind"/> = asset / field / entity / component、<see cref="Class"/> = ScriptData のクラス /
    /// CLR の型 / コンポーネントの型(フィールドならその持ち主の型)/ <c>Entity</c>。<see cref="Entity"/> はエンティティのときだけ。
    /// <see cref="SwitchedLevel"/> = この op のためにレベルを開いた(切り替えた)。
    /// </summary>
    public sealed record AssetsDescribeResponse(
        string Path, string Type, string Class, string Object, string Kind, IReadOnlyList<AssetFieldDto> Fields, EntityDescription? Entity, bool SwitchedLevel) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string> { $"{Path}{(Object.Length > 0 ? " " + Object : string.Empty)}  ({Type}: {Class}{(Kind == "asset" ? string.Empty : ", " + Kind)}){(SwitchedLevel ? " [opened]" : string.Empty)}" };
                if (Entity != null)
                {
                    lines.Add($"  {Entity.Name} {Entity.Object}  path {Entity.Path}  parent {(Entity.Parent == 0 ? "-" : "e" + Entity.Parent)}{(Entity.Derived ? " (derived)" : string.Empty)}");
                    lines.Add($"  children: {(Entity.Children.Count == 0 ? "-" : string.Join(", ", Entity.Children.Select(c => $"{c.Name} {c.Object}")))}");
                    lines.Add($"  components: {(Entity.Components.Count == 0 ? "-" : string.Join(", ", Entity.Components.Select(c => $"{c.Type} {c.Object}")))}");
                }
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

    /// <summary><c>zen assets get &lt;asset&gt; [object]</c> — 今の値(JSON)。本体・コンポーネント = 全項目のオブジェクト、フィールド = その値。</summary>
    [Operation("assets.get", Description = "Read the current value as JSON: all fields of the asset (object omitted) or of a component inside a level, or one field (fields/<Field>, e<id>/c<id>/fields/<Field>). The same form assets set / level set accept",
        Target = OperationTarget.Headless, ReadOnly = true, Affinity = ThreadAffinity.Main, TimeoutSeconds = 60)]
    public sealed record AssetsGetRequest : IOperationRequest<AssetsGetResponse>
    {
        [Argument(Description = "Virtual path of the asset")]
        public string Path { get; init; } = string.Empty;

        [Argument(Description = "Object inside the asset (omit for all fields of the asset itself): fields/<Field> or a field name, e<id>/type/<Type>, e<id>/c<id>/fields/<Field>", Optional = true)]
        public string? Object { get; init; }
    }

    public sealed record AssetsGetResponse(string Path, string Object, JsonNode? Value) : IHasSummary
    {
        public string Summary => Value?.ToJsonString(OperationSchema.JsonIndented) ?? "null";
    }

    /// <summary><c>zen assets set &lt;path&gt; &lt;json&gt; [--no-save] [--dry-run]</c> — 検証・変更・保存・再読込のどこまで完了したかを返す。</summary>
    [Operation("assets.set", Description = "Set field values of an asset from a JSON object (ScriptData values, or the [ZnProperty] fields of any other asset = the same fields as assets.describe); validates types/ranges/choices first, then applies, saves and reports how far it got (validated/applied/undo/saved/reloaded). Delegated to the running editor when one owns the project",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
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
