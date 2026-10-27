using System.Collections.Generic;

namespace ZenEditor.Operations.Contracts
{
    // World / Entity の構造編集(Docs/Design/Operations.md §6f.4 段 3-b)。語彙は C# API(World.CreateEntity / Entity.AddComponent / RemoveComponent /
    // SetParent / Destroy)。[asset] 省略 = エディタコアが開いている World。レベルは ISceneService の文書、Prefab は開いているタブの文書(無ければ
    // 共有実体から組んで保存)。対象は object(§6f.2: e<id> / 名前の経路 Root/Lamp / e<id>/c<id> / e<id>/type/<Type>)。組み立てと検証は
    // 旧 level.entity.* / level.component.* と同じ EntityEdits / EntityDocument.DeleteChangesFor(旧 5 本は段 5 まで残す)。

    /// <summary><c>zen world create-entity [asset] [--name] [--parent &lt;object&gt;] [--index] [--components A B]</c></summary>
    [Operation("world.create-entity", Description = "Create an entity in a World (a level or a Prefab). Components are added in the given order with their required components resolved (none = a TransformComponent). Same assembly as the editor's Create Entity. [asset] omitted = the World open in the editor. Saves unless --no-save",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record WorldCreateEntityRequest : IOperationRequest<WorldStructureResponse>
    {
        [Argument(Description = "Virtual path of the level or Prefab (e.g. /Game/Sponza/PL_Sponza). Omit for the open World", Optional = true)]
        public string? Asset { get; init; }

        [Option("name", Description = "Entity name (default: Entity)")]
        public string Name { get; init; } = "Entity";

        [Option("parent", Description = "Parent entity: e<id> or a name path (Root/Lamp). Default: a new root")]
        public string? Parent { get; init; }

        [Option("index", Description = "Position among the parent's children (default: last)")]
        public int? Index { get; init; }

        [Option("components", Description = "Component type names to add, in order (e.g. TransformComponent ReflectionProbeComponent)")]
        public string[] Components { get; init; } = [];

        [Option("no-save", Description = "Apply without saving (editor: the World stays dirty / headless: nothing is written)")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    /// <summary><c>zen entity destroy [asset] &lt;object&gt;</c> — 子孫ごと消す(Prefab の配置ルートなら配置ごと)。</summary>
    [Operation("entity.destroy", Description = "Destroy an entity and its descendants (a prefab placement root removes the whole placement). Same as deleting in the editor's outliner. object: e<id> or a name path (Root/Lamp). [asset] omitted = the open World. Saves unless --no-save",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record EntityDestroyRequest : IOperationRequest<WorldStructureResponse>
    {
        [Argument(Description = "Virtual path of the level or Prefab. Omit for the open World", Optional = true)]
        public string? Asset { get; init; }

        [Argument(Description = "The entity: e<id> or a name path from the roots (Root/Lamp)")]
        public string Object { get; init; } = string.Empty;

        [Option("no-save", Description = "Apply without saving")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    /// <summary><c>zen entity set-parent [asset] &lt;object&gt; [--parent &lt;object&gt;] [--index]</c></summary>
    [Operation("entity.set-parent", Description = "Move an entity under another parent (no --parent = make it a root). An entity cannot go under itself or its descendants. Same check as the editor's outliner drag. object: e<id> or a name path. [asset] omitted = the open World. Saves unless --no-save",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record EntitySetParentRequest : IOperationRequest<WorldStructureResponse>
    {
        [Argument(Description = "Virtual path of the level or Prefab. Omit for the open World", Optional = true)]
        public string? Asset { get; init; }

        [Argument(Description = "The entity: e<id> or a name path from the roots (Root/Lamp)")]
        public string Object { get; init; } = string.Empty;

        [Option("parent", Description = "New parent entity: e<id> or a name path (default: a root)")]
        public string? Parent { get; init; }

        [Option("index", Description = "Position among the new parent's children (default: last)")]
        public int? Index { get; init; }

        [Option("no-save", Description = "Apply without saving")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    /// <summary><c>zen entity add-component [asset] &lt;object&gt; &lt;type&gt;</c></summary>
    [Operation("entity.add-component", Description = "Add a component of the given type to an entity, resolving its required components first (one Undo step). Types that allow only one per entity (e.g. TransformComponent) are refused when present. Same as the editor's Add Component. object: e<id> or a name path. [asset] omitted = the open World. Saves unless --no-save",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record EntityAddComponentRequest : IOperationRequest<WorldStructureResponse>
    {
        [Argument(Description = "Virtual path of the level or Prefab. Omit for the open World", Optional = true)]
        public string? Asset { get; init; }

        [Argument(Description = "The entity: e<id> or a name path from the roots (Root/Lamp)")]
        public string Object { get; init; } = string.Empty;

        [Argument(Description = "Component type name (e.g. ReflectionProbeComponent)")]
        public string Type { get; init; } = string.Empty;

        [Option("no-save", Description = "Apply without saving")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    /// <summary><c>zen entity remove-component [asset] &lt;object&gt;</c> — <c>object</c> はコンポーネント(<c>e&lt;id&gt;/c&lt;id&gt;</c> / <c>e&lt;id&gt;/type/&lt;Type&gt;</c> / <c>Root/Lamp/&lt;Type&gt;</c>)。</summary>
    [Operation("entity.remove-component", Description = "Remove a component from an entity. On a prefab instance this is recorded as a removed-component override, like in the editor. object: the component, e<id>/c<id>, e<id>/type/<Type> or a name path with the type (Root/Lamp/ReflectionProbeComponent). [asset] omitted = the open World. Saves unless --no-save",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record EntityRemoveComponentRequest : IOperationRequest<WorldStructureResponse>
    {
        [Argument(Description = "Virtual path of the level or Prefab. Omit for the open World", Optional = true)]
        public string? Asset { get; init; }

        [Argument(Description = "The component: e<id>/c<id>, e<id>/type/<Type> or a name path ending with the type (Root/Lamp/ReflectionProbeComponent)")]
        public string Object { get; init; } = string.Empty;

        [Option("no-save", Description = "Apply without saving")]
        public bool NoSave { get; init; }

        [Option("dry-run", Description = "Validate and compute the change without applying anything")]
        public bool DryRun { get; init; }
    }

    /// <summary>
    /// 構造編集の応答(5 本で同じ形)。<see cref="Entity"/> = 対象の <c>object</c>(正規形 <c>e&lt;id&gt;</c>。作成なら新しい個体)、<see cref="Parent"/> = 親の
    /// <c>object</c>(ルートなら空)、<see cref="Components"/> = 足した/消したコンポーネント(<c>Type#id</c>。add は依存 → 主の順)、
    /// <see cref="Entities"/> = 増えた/消えた個体の <c>object</c>(削除は子孫を含む)。<see cref="OpenInEditor"/> = エディタが表示している文書へ当てた
    /// (false = どこにも開いていない Prefab を共有実体から組んで書いた。Undo は無い)。
    /// </summary>
    public sealed record WorldStructureResponse(
        string Asset, string Action, string Entity, string EntityName, string Parent,
        IReadOnlyList<string> Components, IReadOnlyList<string> Entities,
        bool Applied, bool Saved, bool OpenInEditor, string Host, OperationChange Change) : IHasSummary, IHasChange
    {
        public string Summary
        {
            get
            {
                string state = Applied ? (Saved ? "applied, saved" : "applied, not saved") : Change.WouldChange ? "not applied (dry run)" : "no change";
                var lines = new List<string>
                {
                    $"{Asset}: {Action} {EntityName} {Entity}: {state}{(OpenInEditor ? " [open in editor]" : string.Empty)} [{Host}]",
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
