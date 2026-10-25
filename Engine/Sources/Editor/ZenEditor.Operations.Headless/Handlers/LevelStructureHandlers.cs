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
    /// <see cref="IEntityAssetEditHost"/> だけが持つ。計画(検証)は GUI と共通の <see cref="EntityEdits"/> /
    /// <see cref="EntityDocument.DeleteChangesFor"/>、適用は <see cref="EntityDocument.ApplyLocalChanges"/> の 1 回 = Undo 1 段。
    /// 開いてから確定までは await しない(エディタでは UI スレッドの 1 区間で 検査 → 適用 → 確定)。
    /// </summary>
    internal static class LevelStructure
    {
        internal const string Hint = "Entity and component ids: `zen level entity list <level>`. Component type names: the editor's Add Component menu or the reflection schema.";

        internal static Entity RequireEntity(EntityAssetEdit edit, long id) =>
            edit.Document.Index.TryGetEntity(new EntityId((ulong)id), out Entity entity)
                ? entity
                : throw new OperationException($"Entity {id} not found in {edit.VirtualPath}.", OperationExitCode.InvalidArguments) { Hint = Hint };

        internal static EntityFactory RequireFactory(EntityFactory? factory) =>
            factory ?? throw new OperationException("The reflection schema is not loaded, so components cannot be created.")
                { Hint = "Build the runtime once (it dumps the schema) and retry." };

        internal static Exception Invalid(string message) =>
            new OperationException(message, OperationExitCode.InvalidArguments) { Hint = Hint };

        internal static string EntityPath(EntityAssetEdit edit, Entity entity) => $"{edit.VirtualPath}:{entity.Name}#{entity.Id.Value}";

        /// <summary>
        /// 拡張(Prefab の配置など)を載せていない文書で、兄弟の並びや木を変える操作を拒否する。配置の個体は文書に現れないが、
        /// 配置の記録は「全兄弟の中での位置」で保存され、次に開くとその位置へ差し込まれる。見えている兄弟だけで位置を決めると
        /// 開いたときの並びがずれ、親を消すと配置が残る。末尾への追加だけは記録の位置を動かさないので許す(呼び手が判断)。
        /// </summary>
        internal static void RequireLoadedExtensions(EntityAssetEdit edit, string what)
        {
            if (edit.HasUnloadedExtensions)
            {
                throw new OperationException($"{edit.VirtualPath} has document extension data (e.g. prefab placements) that is only loaded when the level is open in the editor; {what} here could misplace or leave behind placed entities.",
                    OperationExitCode.InvalidArguments) { Hint = "Open the level in the editor and retry (the editor applies the operation to the open document)." };
            }
        }

        internal static string ComponentLabel(ComponentInstance component) => $"{component.Type.Name}#{component.Id.Value}";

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
        internal static async Task<LevelStructureResponse> FinishAsync(IEntityAssetEditHost host, EntityAssetEdit edit, string action,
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
                components, entities, applied, saved, edit.IsOpenInEditor, host.Name,
                new OperationChange(changes.Count > 0, affected));
        }
    }

    internal sealed class LevelEntityCreateHandler(IEntityAssetEditHost levels, EntityFactory? factory = null)
        : IOperationHandler<LevelEntityCreateRequest, LevelStructureResponse>
    {
        public async Task<LevelStructureResponse> HandleAsync(LevelEntityCreateRequest request, OperationContext context)
        {
            EntityFactory entities = LevelStructure.RequireFactory(factory);
            EntityAssetEdit edit = await levels.OpenAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            var parent = new EntityId((ulong)(request.Parent ?? 0));
            if (request.Index != null)
            {
                LevelStructure.RequireLoadedExtensions(edit, "inserting at --index");
            }
            EntityEdits.CreatePlan plan = EntityEdits.PlanCreate(edit.Document, entities, request.Name, request.Components, parent, request.Index);
            if (plan.Entity is not { } entity)
            {
                throw LevelStructure.Invalid(plan.Error!);
            }
            string path = LevelStructure.EntityPath(edit, entity);
            var affected = new List<OperationChangeEntry> { new("entity", path, LevelStructure.Fields(("parent", null, (long)parent.Value))) };
            affected.AddRange(entity.Components.Select(c => new OperationChangeEntry("component", $"{path}/{LevelStructure.ComponentLabel(c)}",
                LevelStructure.Fields(("added", false, true)))));
            return await LevelStructure.FinishAsync(levels, edit, "create", entity, parent, plan.Changes, "Create Entity",
                entity.Components.Select(LevelStructure.ComponentLabel).ToList(), [(long)entity.Id.Value], affected,
                request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }

    internal sealed class LevelEntityDeleteHandler(IEntityAssetEditHost levels)
        : IOperationHandler<LevelEntityDeleteRequest, LevelStructureResponse>
    {
        public async Task<LevelStructureResponse> HandleAsync(LevelEntityDeleteRequest request, OperationContext context)
        {
            EntityAssetEdit edit = await levels.OpenAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            Entity entity = LevelStructure.RequireEntity(edit, request.Entity);
            // ファイルから組んだ文書には Prefab の配置などの個体が載っていない = 子孫ごと消せない(配置の記録が残り、次に開くとルートへ復活する)。
            LevelStructure.RequireLoadedExtensions(edit, "deleting");
            EntityId parent = edit.Document.Index.ParentOf(entity.Id);
            IReadOnlyList<long> removed = LevelStructure.Subtree(entity);
            // 削除の意味は文書(拡張)が決める: Prefab の配置ルートなら配置ごと。アウトライナーの削除と同じ入口。
            IReadOnlyList<ISceneChange> changes = edit.Document.DeleteChangesFor(entity);
            var affected = new List<OperationChangeEntry>
            {
                new("entity", LevelStructure.EntityPath(edit, entity), LevelStructure.Fields(("deleted", false, true), ("descendants", null, removed.Count - 1))),
            };
            return await LevelStructure.FinishAsync(levels, edit, "delete", entity, parent, changes, "Delete Entity",
                [], removed, affected, request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }

    internal sealed class LevelEntityReparentHandler(IEntityAssetEditHost levels)
        : IOperationHandler<LevelEntityReparentRequest, LevelStructureResponse>
    {
        public async Task<LevelStructureResponse> HandleAsync(LevelEntityReparentRequest request, OperationContext context)
        {
            EntityAssetEdit edit = await levels.OpenAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            Entity entity = LevelStructure.RequireEntity(edit, request.Entity);
            // 外す側・入れる側どちらの兄弟の並びにも、見えない配置の記録の位置が絡む。
            LevelStructure.RequireLoadedExtensions(edit, "reparenting");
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
                affected.Add(new("entity", LevelStructure.EntityPath(edit, entity),
                    LevelStructure.Fields(("parent", (long)oldParent.Value, (long)newParent.Value), ("index", oldIndex, move.NewIndex))));
            }
            return await LevelStructure.FinishAsync(levels, edit, "reparent", entity, newParent, plan.Changes, "Reparent Entity",
                [], [(long)entity.Id.Value], affected, request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }

    internal sealed class LevelComponentAddHandler(IEntityAssetEditHost levels, EntityFactory? factory = null)
        : IOperationHandler<LevelComponentAddRequest, LevelStructureResponse>
    {
        public async Task<LevelStructureResponse> HandleAsync(LevelComponentAddRequest request, OperationContext context)
        {
            EntityFactory entities = LevelStructure.RequireFactory(factory);
            EntityAssetEdit edit = await levels.OpenAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            Entity entity = LevelStructure.RequireEntity(edit, request.Entity);
            EntityEdits.AddComponentPlan plan = EntityEdits.PlanAddComponent(edit.Document, entity, entities, request.Type);
            if (plan.Component is not { } component)
            {
                throw LevelStructure.Invalid(plan.Error!);
            }
            string path = LevelStructure.EntityPath(edit, entity);
            var added = plan.Dependencies.Append(component).ToList();
            var affected = added.Select(c => new OperationChangeEntry("component", $"{path}/{LevelStructure.ComponentLabel(c)}",
                LevelStructure.Fields(("added", false, true)))).ToList();
            return await LevelStructure.FinishAsync(levels, edit, "add component", entity, edit.Document.Index.ParentOf(entity.Id),
                plan.Changes, "Add Component", added.Select(LevelStructure.ComponentLabel).ToList(), [(long)entity.Id.Value], affected,
                request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }

    internal sealed class LevelComponentRemoveHandler(IEntityAssetEditHost levels)
        : IOperationHandler<LevelComponentRemoveRequest, LevelStructureResponse>
    {
        public async Task<LevelStructureResponse> HandleAsync(LevelComponentRemoveRequest request, OperationContext context)
        {
            EntityAssetEdit edit = await levels.OpenAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            Entity entity = LevelStructure.RequireEntity(edit, request.Entity);
            ComponentInstance component = LevelSetHandler.ResolveComponent(entity, request.Component);
            EntityEdits.Plan plan = EntityEdits.PlanRemoveComponent(entity, component);
            if (plan.Error != null)
            {
                throw LevelStructure.Invalid(plan.Error);
            }
            var affected = new List<OperationChangeEntry>
            {
                new("component", $"{LevelStructure.EntityPath(edit, entity)}/{LevelStructure.ComponentLabel(component)}", LevelStructure.Fields(("removed", false, true))),
            };
            return await LevelStructure.FinishAsync(levels, edit, "remove component", entity, edit.Document.Index.ParentOf(entity.Id),
                plan.Changes, "Remove Component", [LevelStructure.ComponentLabel(component)], [(long)entity.Id.Value], affected,
                request.DryRun, request.NoSave, context).ConfigureAwait(true);
        }
    }
}
