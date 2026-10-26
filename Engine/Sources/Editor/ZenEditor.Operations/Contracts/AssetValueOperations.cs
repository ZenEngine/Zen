using System.Collections.Generic;
using System.Linq;
using System.Text.Json.Nodes;

namespace ZenEditor.Operations.Contracts
{
    // アセットの値の読み書き(Docs/Design/Operations.md §6f。describe / get / set のどれも全アセット型 + `object`)。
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

    /// <summary>
    /// <c>zen assets set &lt;path&gt; [object] &lt;json&gt; [--no-save] [--dry-run]</c> — アセット本体・コンポーネント(<c>object</c>)の項目を JSON オブジェクトで
    /// 部分的に書く(書いた項目だけ。構造体は中へ再帰)。<c>object</c> が 1 項目(<c>fields/Rate</c> / <c>e1/c2/fields/_radius</c>)なら JSON はその値。
    /// 名前・型・範囲・参照を先に検査し、1 つでも誤りがあれば何も変えない。検証・変更・保存・再読込のどこまで完了したかを返す。
    /// 値の中の参照はアセット = GUID 文字列か <c>{"path": "/Game/…"}</c>、エンティティ = 参照の文字列か <c>{"id": n}</c> / <c>{"name": "…"}</c>(§6f.2)。
    /// </summary>
    [Operation("assets.set", Description = "Set field values of any asset from JSON: the asset itself (object omitted) or a component in a level (e<id>/type/<Type>) take a JSON object of fields (only the given fields change; structs are patched recursively); one field (fields/<Field>, e<id>/c<id>/fields/<Field>) takes its value. Validates names/types/ranges/references first and changes nothing on error. Asset references accept a GUID or {\"path\": \"/Game/...\"}, entity references \"<id>\" or {\"id\": n} / {\"name\": \"...\"}. Levels are edited in the open document (one Undo step). Saves unless --no-save. Delegated to the running editor when one owns the project",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record AssetsSetRequest : IOperationRequest<AssetsSetResponse>
    {
        [Argument(Description = "Virtual path of the asset (e.g. /Game/Data/Weapons/Shooter, /Game/Textures/T_Rock, /Game/Sponza/PL_Sponza)")]
        public string Path { get; init; } = string.Empty;

        [Argument(Description = "Object inside the asset (omit for the asset itself): fields/<Field>, e<id>/type/<Type>, e<id>/c<id>, Root/Lamp/LightComponent, e<id>/c<id>/fields/<Field>", Optional = true)]
        public string? Object { get; init; }

        [Argument(Description = "JSON object of field values, e.g. {\"Acceleration\": 14} or {\"_rotation\": {\"_x\": 0.1}}; for a single field its value, e.g. 14")]
        public string Values { get; init; } = "{}";

        [Option("no-save", Description = "Apply in memory only (editor) / do not write the file (headless)")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    public sealed record AssetsSetStages(bool Validated, bool Applied, string Undo, bool Saved, string ReloadedEditor, string ReloadedRuntime);

    /// <summary><see cref="Object"/> = 書いた対象の正規形(本体は空。1 項目を指したときはその持ち主 = 本体 / コンポーネントで、項目は <c>change</c> の中)。</summary>
    public sealed record AssetsSetResponse(
        string Path, string Object, AssetsSetStages Stages, IReadOnlyList<string> Errors, OperationChange? Change, string Host) : IHasSummary, IHasChange
    {
        public string Summary
        {
            get
            {
                if (Errors.Count > 0)
                {
                    return "validation failed:\n  " + string.Join("\n  ", Errors);
                }
                string target = Object.Length > 0 ? $"{Path} {Object}" : Path;
                var lines = new List<string>
                {
                    $"{target}: validated={Stages.Validated} applied={Stages.Applied} undo={Stages.Undo} saved={Stages.Saved} reloaded(editor={Stages.ReloadedEditor}, runtime={Stages.ReloadedRuntime}) [{Host}]",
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
