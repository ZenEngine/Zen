using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// 構造編集 5 本の共通部(Docs/Design/SceneEditModel.md §5)。zen.exe とエディタが同じハンドラを使い、文書と保存の違いは
    /// <see cref="LevelEditing"/> だけが持つ。計画(検証)は GUI と共通の <see cref="EntityEdits"/> /
    /// <see cref="EntityDocument.DeleteChangesFor"/>、適用は <see cref="EntityDocument.ApplyLocalChanges"/> の 1 回 = Undo 1 段。
    /// 開いてから確定までは await しない(エディタでは UI スレッドの 1 区間で 検査 → 適用 → 確定)。
    /// </summary>
    internal static class LevelStructure
    {
        internal const string Hint = "Entity and component ids: `zen level entity list <level>`. Component type names: the editor's Add Component menu or the reflection schema.";

        internal static Entity RequireEntity(LevelEdit edit, long id) =>
            edit.Document.Index.TryGetEntity(new EntityId((ulong)id), out Entity entity)
                ? entity
                : throw new OperationException($"Entity {id} not found in {edit.VirtualPath}.", OperationExitCode.InvalidArguments) { Hint = Hint };

        internal static EntityFactory RequireFactory(EntityFactory? factory) =>
            factory ?? throw new OperationException("The reflection schema is not loaded, so components cannot be created.")
                { Hint = "Build the runtime once (it dumps the schema) and retry." };

        internal static Exception Invalid(string message) =>
            new OperationException(message, OperationExitCode.InvalidArguments) { Hint = Hint };

        /// <summary><c>change.affected[].object</c> の正規形(Operations.md §6f.2): エンティティ = <c>e&lt;id&gt;</c>。</summary>
        internal static string EntityObject(Entity entity) => $"e{entity.Id.Value}";

        /// <summary><c>change.affected[].object</c> の正規形: コンポーネント = <c>e&lt;id&gt;/c&lt;id&gt;</c>。</summary>
        internal static string ComponentObject(Entity entity, ComponentInstance component) => $"e{entity.Id.Value}/c{component.Id.Value}";

        internal static string ComponentLabel(ComponentInstance component) => $"{component.Type.Name}#{component.Id.Value}";

        internal static OperationChangeEntry EntityEntry(LevelEdit edit, Entity entity, params (string Key, object? Before, object? After)[] fields) =>
            new("entity", edit.VirtualPath, EntityObject(entity), Fields(fields));

        internal static OperationChangeEntry ComponentEntry(LevelEdit edit, Entity entity, ComponentInstance component, params (string Key, object? Before, object? After)[] fields) =>
            new("component", edit.VirtualPath, ComponentObject(entity, component), Fields(fields));

        internal static IReadOnlyList<long> Subtree(Entity entity)
        {
            var ids = new List<long>();
            void Walk(Entity e)
            {
                ids.Add((long)e.Id.Value);
                foreach (Entity child in e.Children)
                {
                    Walk(child);
                }
            }
            Walk(entity);
            return ids;
        }

        internal static Dictionary<string, OperationFieldChange> Fields(params (string Key, object? Before, object? After)[] fields) =>
            fields.ToDictionary(f => f.Key, f => new OperationFieldChange(f.Before, f.After), StringComparer.Ordinal);

        /// <summary>計画を(dry-run でなければ)1 回で適用して確定し、応答を組む。</summary>
        internal static async Task<LevelStructureResponse> FinishAsync(LevelEditing host, LevelEdit edit, string action,
            Entity entity, EntityId parent, IReadOnlyList<ISceneChange> changes, string label,
            IReadOnlyList<string> components, IReadOnlyList<long> entities, IReadOnlyList<OperationChangeEntry> affected,
            bool dryRun, bool noSave, OperationContext context)
        {
            bool applied = false;
            bool saved = false;
            if (!dryRun && changes.Count > 0)
            {
                edit.Apply(changes, label);
                applied = true;
                saved = await edit.CommitAsync(!noSave, context.Cancellation).ConfigureAwait(true);
            }
            return new LevelStructureResponse(edit.VirtualPath, action, (long)entity.Id.Value, entity.Name, (long)parent.Value,
                components, entities, applied, saved, edit.IsOpenInEditor, host.HostName,
                new OperationChange(changes.Count > 0, affected));
        }
    }

    internal sealed class LevelEntityCreateHandler(LevelEditing levels, EntityFactory? factory = null)
        : IOperationHandler<LevelEntityCreateRequest, LevelStructureResponse>
    {
        public async Task<LevelStructureResponse> HandleAsync(LevelEntityCreateRequest request, OperationContext context)
        {
            EntityFactory entities = LevelStructure.RequireFactory(factory);
            LevelEdit edit = await levels.OpenAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            var parent = new EntityId((ulong)(request.Parent ?? 0));
            EntityEdits.CreatePlan plan = EntityEdits.PlanCreate(edit.Document, entities, request.Name, request.Components, parent, request.Index);
            if (plan.Entity is not { } entity)
            {
                throw LevelStructure.Invalid(plan.Error!);
            }
            var affected = new List<OperationChangeEntry> { LevelStructure.EntityEntry(edit, entity, ("parent", null, (long)parent.Value)) };
            affected.AddRange(entity.Components.Select(c => LevelStructure.ComponentEntry(edit, entity, c, ("added", false, true))));
            return await LevelStructure.FinishAsync(levels, edit, "create", entity, parent, plan.Changes, "Create Entity",
                entity.Components.Select(LevelStructure.ComponentLabel).ToList(), [(long)entity.Id.Value], affected,
                request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }

    internal sealed class LevelEntityDeleteHandler(LevelEditing levels)
        : IOperationHandler<LevelEntityDeleteRequest, LevelStructureResponse>
    {
        public async Task<LevelStructureResponse> HandleAsync(LevelEntityDeleteRequest request, OperationContext context)
        {
            LevelEdit edit = await levels.OpenAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            Entity entity = LevelStructure.RequireEntity(edit, request.Entity);
            EntityId parent = edit.Document.Index.ParentOf(entity.Id);
            IReadOnlyList<long> removed = LevelStructure.Subtree(entity);
            // 削除の意味は文書(拡張)が決める: Prefab の配置ルートなら配置ごと。アウトライナーの削除と同じ入口。
            IReadOnlyList<ISceneChange> changes = edit.Document.DeleteChangesFor(entity);
            var affected = new List<OperationChangeEntry>
            {
                LevelStructure.EntityEntry(edit, entity, ("deleted", false, true), ("descendants", null, removed.Count - 1)),
            };
            return await LevelStructure.FinishAsync(levels, edit, "delete", entity, parent, changes, "Delete Entity",
                [], removed, affected, request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }

    internal sealed class LevelEntityReparentHandler(LevelEditing levels)
        : IOperationHandler<LevelEntityReparentRequest, LevelStructureResponse>
    {
        public async Task<LevelStructureResponse> HandleAsync(LevelEntityReparentRequest request, OperationContext context)
        {
            LevelEdit edit = await levels.OpenAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            Entity entity = LevelStructure.RequireEntity(edit, request.Entity);
            EntityId oldParent = edit.Document.Index.ParentOf(entity.Id);
            int oldIndex = edit.Document.IndexInParent(entity.Id);
            var newParent = new EntityId((ulong)(request.Parent ?? 0));
            EntityEdits.Plan plan = EntityEdits.PlanReparent(edit.Document, entity.Id, newParent, request.Index);
            if (plan.Error != null)
            {
                throw LevelStructure.Invalid(plan.Error);
            }
            // 計画が空 = 親も位置も変わらない(PlanReparent が範囲を検査し、変わらなければ空にする)。
            var affected = new List<OperationChangeEntry>();
            if (plan.Changes.OfType<ReparentEntity>().SingleOrDefault() is { } move)
            {
                affected.Add(LevelStructure.EntityEntry(edit, entity, ("parent", (long)oldParent.Value, (long)newParent.Value), ("index", oldIndex, move.NewIndex)));
            }
            return await LevelStructure.FinishAsync(levels, edit, "reparent", entity, newParent, plan.Changes, "Reparent Entity",
                [], [(long)entity.Id.Value], affected, request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }

    internal sealed class LevelComponentAddHandler(LevelEditing levels, EntityFactory? factory = null)
        : IOperationHandler<LevelComponentAddRequest, LevelStructureResponse>
    {
        public async Task<LevelStructureResponse> HandleAsync(LevelComponentAddRequest request, OperationContext context)
        {
            EntityFactory entities = LevelStructure.RequireFactory(factory);
            LevelEdit edit = await levels.OpenAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            Entity entity = LevelStructure.RequireEntity(edit, request.Entity);
            EntityEdits.AddComponentPlan plan = EntityEdits.PlanAddComponent(edit.Document, entity, entities, request.Type);
            if (plan.Component is not { } component)
            {
                throw LevelStructure.Invalid(plan.Error!);
            }
            var added = plan.Dependencies.Append(component).ToList();
            var affected = added.Select(c => LevelStructure.ComponentEntry(edit, entity, c, ("added", false, true))).ToList();
            return await LevelStructure.FinishAsync(levels, edit, "add component", entity, edit.Document.Index.ParentOf(entity.Id),
                plan.Changes, "Add Component", added.Select(LevelStructure.ComponentLabel).ToList(), [(long)entity.Id.Value], affected,
                request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }

    internal sealed class LevelComponentRemoveHandler(LevelEditing levels)
        : IOperationHandler<LevelComponentRemoveRequest, LevelStructureResponse>
    {
        public async Task<LevelStructureResponse> HandleAsync(LevelComponentRemoveRequest request, OperationContext context)
        {
            LevelEdit edit = await levels.OpenAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            Entity entity = LevelStructure.RequireEntity(edit, request.Entity);
            ComponentInstance component = LevelSetHandler.ResolveComponent(entity, request.Component);
            EntityEdits.Plan plan = EntityEdits.PlanRemoveComponent(entity, component);
            if (plan.Error != null)
            {
                throw LevelStructure.Invalid(plan.Error);
            }
            var affected = new List<OperationChangeEntry>
            {
                LevelStructure.ComponentEntry(edit, entity, component, ("removed", false, true)),
            };
            return await LevelStructure.FinishAsync(levels, edit, "remove component", entity, edit.Document.Index.ParentOf(entity.Id),
                plan.Changes, "Remove Component", [LevelStructure.ComponentLabel(component)], [(long)entity.Id.Value], affected,
                request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }
}
