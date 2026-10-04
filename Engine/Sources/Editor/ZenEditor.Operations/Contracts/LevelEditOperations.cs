using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen level set &lt;level&gt; &lt;entity&gt; &lt;component&gt; &lt;json&gt; [--no-save] [--dry-run]</c> — レベルのコンポーネントの値を書く
    /// (Docs/Design/SceneEditModel.md §4)。書いたフィールドだけを変える(構造体は中へ再帰。書かなかったサブフィールドは今の値のまま)。
    /// 名前・型・範囲を先に検査し、1 つでも誤りがあれば何も変えない。値の書き方は <c>scene dump --components</c> の出力と同じ。
    /// エディタが生きていれば委譲され、そのレベルを開いていれば GUI の編集と同じ経路(Undo 1 段・dirty・ランタイム同期)で当たる。
    /// </summary>
    [Operation("level.set", Description = "Set component field values of an entity in a level from a JSON object (only the given fields; structs are patched recursively). Validates names/types/ranges first and changes nothing on error. In the editor, an open level is edited like the GUI (one Undo step, dirty, synced to the runtime). Saves unless --no-save",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record LevelSetRequest : IOperationRequest<LevelSetResponse>
    {
        [Argument(Description = "Virtual path of the level (e.g. /Game/Sponza/PL_Sponza)")]
        public string Level { get; init; } = string.Empty;

        [Argument(Description = "Entity id (see scene dump)")]
        public long Entity { get; init; }

        [Argument(Description = "Component id, or component type name when the entity has exactly one of that type (e.g. DirectionalLightComponent)")]
        public string Component { get; init; } = string.Empty;

        [Argument(Description = "JSON object of field values in the scene dump form, e.g. {\"_intensity\": 5} or {\"_rotation\": {\"_x\": 0.1, \"_y\": 0.2, \"_z\": 0, \"_w\": 0.97}}")]
        public string Values { get; init; } = "{}";

        [Option("no-save", Description = "Apply without saving (editor: the level stays dirty / headless: nothing is written)")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    public sealed record LevelSetResponse(
        string Level, long Entity, string EntityName, long Component, string ComponentType,
        bool Applied, bool Saved, bool OpenInEditor, string Host, OperationChange Change) : IHasSummary, IHasChange
    {
        public string Summary
        {
            get
            {
                string state = Applied ? (Saved ? "applied, saved" : "applied, not saved") : Change.WouldChange ? "not applied (dry run)" : "no change";
                var lines = new List<string>
                {
                    $"{Level}: {EntityName} #{Entity} / {ComponentType} #{Component}: {state}{(OpenInEditor ? " [open in editor]" : string.Empty)} [{Host}]",
                };
                foreach (OperationChangeEntry entry in Change.Affected)
                {
                    lines.AddRange(entry.Fields.Select(f => $"  {f.Key}: {f.Value.Before} -> {f.Value.After}"));
                }
                return string.Join(System.Environment.NewLine, lines);
            }
        }
    }
}
