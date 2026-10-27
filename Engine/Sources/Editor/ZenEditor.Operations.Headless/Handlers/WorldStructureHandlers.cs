using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// World / Entity の構造編集 5 本の共通部(Operations.md §6f.4 段 3-b)。<see cref="LevelStructure"/>(旧 level.* 5 本)と同じ組み立てで、
    /// 違いは対象を <c>object</c>(<see cref="ObjectPath"/>)で指すことと、文書が Prefab(タブ / 共有実体)でもよいこと(<see cref="LevelEditing.OpenWorldAsync"/>)。
    /// 開いてから確定までは await しない。
    /// </summary>
    internal static class WorldStructure
    {
        internal const string Hint = "Entities: `zen world list-entities [asset]` / `zen world find-entity [asset] <name>` (e<id> or a name path such as Root/Lamp). Component type names: the editor's Add Component menu or the reflection schema.";

        /// <summary><c>object</c> をエンティティに解決する(コンポーネントやフィールドを指していれば引数エラー)。</summary>
        internal static Entity RequireEntity(LevelEdit edit, EntityFactory? factory, string path, string what)
        {
            if (string.IsNullOrWhiteSpace(path))
            {
                throw Invalid($"{what} is required");
            }
            return ObjectPath.Resolve(edit.Document, factory?.Registry, path) switch
            {
                EntityTarget entity => entity.Entity,
                _ => throw new OperationException($"{what} must name an entity, but '{path}' does not", OperationExitCode.InvalidArguments)
                    { Hint = "Use e<id> or a name path (Root/Lamp); drop the component / field part." },
            };
        }

        /// <summary><c>--parent</c>: 省略 = ルート(<see cref="EntityId"/> 0)。</summary>
        internal static EntityId ParentOf(LevelEdit edit, EntityFactory? factory, string? parent) =>
            string.IsNullOrWhiteSpace(parent) ? default : RequireEntity(edit, factory, parent, "--parent").Id;

        /// <summary><c>object</c> をコンポーネントに解決する(エンティティを指していれば、何を付け足せばよいかを hint に)。</summary>
        internal static (Entity Entity, ComponentInstance Component) RequireComponent(LevelEdit edit, EntityFactory? factory, string path)
        {
            if (string.IsNullOrWhiteSpace(path))
            {
                throw Invalid("object is required");
            }
            return ObjectPath.Resolve(edit.Document, factory?.Registry, path) switch
            {
                ComponentTarget component => (component.Entity, component.Component),
                EntityTarget entity => throw new OperationException($"'{path}' is an entity; name the component to remove", OperationExitCode.InvalidArguments)
                    { Hint = $"Components of {entity.Entity.Name}#{entity.Entity.Id.Value}: {string.Join(", ", entity.Entity.Components.Select(c => $"{c.Type.Name} (e{entity.Entity.Id.Value}/c{c.Id.Value})"))}." },
                _ => throw new OperationException($"object must name a component, but '{path}' does not", OperationExitCode.InvalidArguments)
                    { Hint = "Use e<id>/c<id>, e<id>/type/<Type> or a name path ending with the type (Root/Lamp/ReflectionProbeComponent)." },
            };
        }

        internal static OperationException Invalid(string message) =>
            new(message, OperationExitCode.InvalidArguments) { Hint = Hint };

        /// <summary>親の <c>object</c>(ルートなら空)。</summary>
        internal static string ParentObject(EntityId parent) => parent.Value == 0 ? string.Empty : $"e{parent.Value}";

        /// <summary>計画を(dry-run でなければ)1 回で適用して確定し、応答を組む。</summary>
        internal static async Task<WorldStructureResponse> FinishAsync(LevelEditing host, LevelEdit edit, string action,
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
            return new WorldStructureResponse(edit.VirtualPath, action, LevelStructure.EntityObject(entity), entity.Name, ParentObject(parent),
                components, entities.Select(id => $"e{id}").ToList(), applied, saved, edit.IsOpenInEditor, host.HostName,
                new OperationChange(changes.Count > 0, affected));
        }
    }

    internal sealed class WorldCreateEntityHandler(LevelEditing worlds, EntityFactory? factory = null)
        : IOperationHandler<WorldCreateEntityRequest, WorldStructureResponse>
    {
        public async Task<WorldStructureResponse> HandleAsync(WorldCreateEntityRequest request, OperationContext context)
        {
            EntityFactory entities = LevelStructure.RequireFactory(factory);
            LevelEdit edit = await worlds.OpenWorldAsync(request.Asset, context.Cancellation).ConfigureAwait(true);
            EntityId parent = WorldStructure.ParentOf(edit, factory, request.Parent);
            EntityEdits.CreatePlan plan = EntityEdits.PlanCreate(edit.Document, entities, request.Name, request.Components, parent, request.Index);
            if (plan.Entity is not { } entity)
            {
                throw WorldStructure.Invalid(plan.Error!);
            }
            var affected = new List<OperationChangeEntry> { LevelStructure.EntityEntry(edit, entity, ("parent", null, WorldStructure.ParentObject(parent))) };
            affected.AddRange(entity.Components.Select(c => LevelStructure.ComponentEntry(edit, entity, c, ("added", false, true))));
            return await WorldStructure.FinishAsync(worlds, edit, "create-entity", entity, parent, plan.Changes, "Create Entity",
                entity.Components.Select(LevelStructure.ComponentLabel).ToList(), [(long)entity.Id.Value], affected,
                request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }

    internal sealed class EntityDestroyHandler(LevelEditing worlds, EntityFactory? factory = null)
        : IOperationHandler<EntityDestroyRequest, WorldStructureResponse>
    {
        public async Task<WorldStructureResponse> HandleAsync(EntityDestroyRequest request, OperationContext context)
        {
            LevelEdit edit = await worlds.OpenWorldAsync(request.Asset, context.Cancellation).ConfigureAwait(true);
            Entity entity = WorldStructure.RequireEntity(edit, factory, request.Object, "object");
            EntityId parent = edit.Document.Index.ParentOf(entity.Id);
            IReadOnlyList<long> removed = LevelStructure.Subtree(entity);
            // 削除の意味は文書(拡張)が決める: Prefab の配置ルートなら配置ごと。アウトライナーの削除と同じ入口。
            IReadOnlyList<ISceneChange> changes = edit.Document.DeleteChangesFor(entity);
            var affected = new List<OperationChangeEntry>
            {
                LevelStructure.EntityEntry(edit, entity, ("deleted", false, true), ("descendants", null, removed.Count - 1)),
            };
            return await WorldStructure.FinishAsync(worlds, edit, "destroy", entity, parent, changes, "Delete Entity",
                [], removed, affected, request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }

    internal sealed class EntitySetParentHandler(LevelEditing worlds, EntityFactory? factory = null)
        : IOperationHandler<EntitySetParentRequest, WorldStructureResponse>
    {
        public async Task<WorldStructureResponse> HandleAsync(EntitySetParentRequest request, OperationContext context)
        {
            LevelEdit edit = await worlds.OpenWorldAsync(request.Asset, context.Cancellation).ConfigureAwait(true);
            Entity entity = WorldStructure.RequireEntity(edit, factory, request.Object, "object");
            EntityId oldParent = edit.Document.Index.ParentOf(entity.Id);
            int oldIndex = edit.Document.IndexInParent(entity.Id);
            EntityId newParent = WorldStructure.ParentOf(edit, factory, request.Parent);
            EntityEdits.Plan plan = EntityEdits.PlanReparent(edit.Document, entity.Id, newParent, request.Index);
            if (plan.Error != null)
            {
                throw WorldStructure.Invalid(plan.Error);
            }
            // 計画が空 = 親も位置も変わらない(PlanReparent が範囲を検査し、変わらなければ空にする)。
            var affected = new List<OperationChangeEntry>();
            if (plan.Changes.OfType<ReparentEntity>().SingleOrDefault() is { } move)
            {
                affected.Add(LevelStructure.EntityEntry(edit, entity,
                    ("parent", WorldStructure.ParentObject(oldParent), WorldStructure.ParentObject(newParent)), ("index", oldIndex, move.NewIndex)));
            }
            return await WorldStructure.FinishAsync(worlds, edit, "set-parent", entity, newParent, plan.Changes, "Reparent Entity",
                [], [(long)entity.Id.Value], affected, request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }

    internal sealed class EntityAddComponentHandler(LevelEditing worlds, EntityFactory? factory = null)
        : IOperationHandler<EntityAddComponentRequest, WorldStructureResponse>
    {
        public async Task<WorldStructureResponse> HandleAsync(EntityAddComponentRequest request, OperationContext context)
        {
            EntityFactory entities = LevelStructure.RequireFactory(factory);
            LevelEdit edit = await worlds.OpenWorldAsync(request.Asset, context.Cancellation).ConfigureAwait(true);
            Entity entity = WorldStructure.RequireEntity(edit, factory, request.Object, "object");
            EntityEdits.AddComponentPlan plan = EntityEdits.PlanAddComponent(edit.Document, entity, entities, request.Type);
            if (plan.Component is not { } component)
            {
                throw WorldStructure.Invalid(plan.Error!);
            }
            var added = plan.Dependencies.Append(component).ToList();
            var affected = added.Select(c => LevelStructure.ComponentEntry(edit, entity, c, ("added", false, true))).ToList();
            return await WorldStructure.FinishAsync(worlds, edit, "add-component", entity, edit.Document.Index.ParentOf(entity.Id),
                plan.Changes, "Add Component", added.Select(LevelStructure.ComponentLabel).ToList(), [(long)entity.Id.Value], affected,
                request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }

    internal sealed class EntityRemoveComponentHandler(LevelEditing worlds, EntityFactory? factory = null)
        : IOperationHandler<EntityRemoveComponentRequest, WorldStructureResponse>
    {
        public async Task<WorldStructureResponse> HandleAsync(EntityRemoveComponentRequest request, OperationContext context)
        {
            LevelEdit edit = await worlds.OpenWorldAsync(request.Asset, context.Cancellation).ConfigureAwait(true);
            (Entity entity, ComponentInstance component) = WorldStructure.RequireComponent(edit, factory, request.Object);
            EntityEdits.Plan plan = EntityEdits.PlanRemoveComponent(entity, component);
            if (plan.Error != null)
            {
                throw WorldStructure.Invalid(plan.Error);
            }
            var affected = new List<OperationChangeEntry>
            {
                LevelStructure.ComponentEntry(edit, entity, component, ("removed", false, true)),
            };
            return await WorldStructure.FinishAsync(worlds, edit, "remove-component", entity, edit.Document.Index.ParentOf(entity.Id),
                plan.Changes, "Remove Component", [LevelStructure.ComponentLabel(component)], [(long)entity.Id.Value], affected,
                request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }
}
