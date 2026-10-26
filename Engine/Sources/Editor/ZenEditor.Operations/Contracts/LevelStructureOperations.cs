using System.Collections.Generic;

namespace ZenEditor.Operations.Contracts
{
    // レベルの構造編集(Docs/Design/SceneEditModel.md §5)。level.set と同じく Target = Headless の 1 本・ハンドラ 1 本で、
    // エディタが生きていれば委譲され、そのレベルを開いていれば GUI の編集と同じ経路(Undo 1 段・dirty・ランタイム同期)で当たる。
    // 組み立てと検証は GUI と共通の EntityEdits(作成・付け替え・コンポーネント)と EntityDocument.DeleteChangesFor(削除)。

    /// <summary><c>zen level entity create &lt;level&gt; [--name] [--parent] [--index] [--components A B]</c></summary>
    [Operation("level.entity.create", Description = "Create an entity in a level. Components are added in the given order with their required components resolved (none = a TransformComponent). Same assembly as the editor's Create Entity. Saves unless --no-save",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record LevelEntityCreateRequest : IOperationRequest<LevelStructureResponse>
    {
        [Argument(Description = "Virtual path of the level (e.g. /Game/Sponza/PL_Sponza)")]
        public string Level { get; init; } = string.Empty;

        [Option("name", Description = "Entity name (default: Entity)")]
        public string Name { get; init; } = "Entity";

        [Option("parent", Description = "Parent entity id (default: the level root)")]
        public long? Parent { get; init; }

        [Option("index", Description = "Position among the parent's children (default: last)")]
        public int? Index { get; init; }

        [Option("components", Description = "Component type names to add, in order (e.g. TransformComponent ReflectionProbeComponent)")]
        public string[] Components { get; init; } = [];

        [Option("no-save", Description = "Apply without saving (editor: the level stays dirty / headless: nothing is written)")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    /// <summary><c>zen level entity delete &lt;level&gt; &lt;entity&gt;</c> — 子孫ごと消す(Prefab の配置ルートなら配置ごと)。</summary>
    [Operation("level.entity.delete", Description = "Delete an entity and its descendants from a level (a prefab placement root removes the whole placement). Same as deleting in the editor's outliner. Saves unless --no-save",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record LevelEntityDeleteRequest : IOperationRequest<LevelStructureResponse>
    {
        [Argument(Description = "Virtual path of the level")]
        public string Level { get; init; } = string.Empty;

        [Argument(Description = "Entity id")]
        public long Entity { get; init; }

        [Option("no-save", Description = "Apply without saving")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    /// <summary><c>zen level entity reparent &lt;level&gt; &lt;entity&gt; [--parent] [--index]</c></summary>
    [Operation("level.entity.reparent", Description = "Move an entity under another parent (no --parent = the level root). An entity cannot go under itself or its descendants. Same check as the editor's outliner drag. Saves unless --no-save",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record LevelEntityReparentRequest : IOperationRequest<LevelStructureResponse>
    {
        [Argument(Description = "Virtual path of the level")]
        public string Level { get; init; } = string.Empty;

        [Argument(Description = "Entity id")]
        public long Entity { get; init; }

        [Option("parent", Description = "New parent entity id (default: the level root)")]
        public long? Parent { get; init; }

        [Option("index", Description = "Position among the new parent's children (default: last)")]
        public int? Index { get; init; }

        [Option("no-save", Description = "Apply without saving")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    /// <summary><c>zen level component add &lt;level&gt; &lt;entity&gt; &lt;type&gt;</c></summary>
    [Operation("level.component.add", Description = "Add a component of the given type to an entity, resolving its required components first (one Undo step). Types that allow only one per entity (e.g. TransformComponent) are refused when present. Same as the editor's Add Component. Saves unless --no-save",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record LevelComponentAddRequest : IOperationRequest<LevelStructureResponse>
    {
        [Argument(Description = "Virtual path of the level")]
        public string Level { get; init; } = string.Empty;

        [Argument(Description = "Entity id")]
        public long Entity { get; init; }

        [Argument(Description = "Component type name (e.g. ReflectionProbeComponent)")]
        public string Type { get; init; } = string.Empty;

        [Option("no-save", Description = "Apply without saving")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    /// <summary><c>zen level component remove &lt;level&gt; &lt;entity&gt; &lt;component&gt;</c></summary>
    [Operation("level.component.remove", Description = "Remove a component from an entity (component id, or type name when the entity has exactly one of that type). On a prefab instance this is recorded as a removed-component override, like in the editor. Saves unless --no-save",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record LevelComponentRemoveRequest : IOperationRequest<LevelStructureResponse>
    {
        [Argument(Description = "Virtual path of the level")]
        public string Level { get; init; } = string.Empty;

        [Argument(Description = "Entity id")]
        public long Entity { get; init; }

        [Argument(Description = "Component id, or component type name when the entity has exactly one of that type")]
        public string Component { get; init; } = string.Empty;

        [Option("no-save", Description = "Apply without saving")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    /// <summary>
    /// 構造編集の応答(5 本で同じ形)。<see cref="Entity"/> = 対象(作成なら新しい id)、<see cref="Components"/> = 足した/消したコンポーネント
    /// (<c>Type#id</c>。add は依存 → 主の順)、<see cref="Entities"/> = 増えた/消えたエンティティ(削除は子孫を含む)。
    /// </summary>
    public sealed record LevelStructureResponse(
        string Level, string Action, long Entity, string EntityName, long Parent,
        IReadOnlyList<string> Components, IReadOnlyList<long> Entities,
        bool Applied, bool Saved, bool OpenInEditor, string Host, OperationChange Change) : IHasSummary, IHasChange
    {
        public string Summary
        {
            get
            {
                string state = Applied ? (Saved ? "applied, saved" : "applied, not saved") : Change.WouldChange ? "not applied (dry run)" : "no change";
                var lines = new List<string>
                {
                    $"{Level}: {Action} {EntityName} #{Entity}: {state}{(OpenInEditor ? " [open in editor]" : string.Empty)} [{Host}]",
                };
                foreach (OperationChangeEntry entry in Change.Affected)
                {
                    lines.Add($"  {entry.Kind}: {entry.Object}");
                }
                return string.Join(System.Environment.NewLine, lines);
            }
        }
    }
}
