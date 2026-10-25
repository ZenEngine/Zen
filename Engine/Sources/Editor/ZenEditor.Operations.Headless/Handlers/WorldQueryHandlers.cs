using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>world.list-entities</c>(Docs/Design/Operations.md §6f.4)。どの文書を読むかは <see cref="LevelEditing.ReadAsync"/> だけが知る
    /// (`[asset]` 省略 = 開いている World)。走査は <see cref="EntityListing"/>(旧 <c>level.entity.list</c> と同じ)。読むだけ。
    /// </summary>
    internal sealed class WorldListEntitiesHandler(LevelEditing levels, EntityFactory? factory = null)
        : IOperationHandler<WorldListEntitiesRequest, WorldListEntitiesResponse>
    {
        public async Task<WorldListEntitiesResponse> HandleAsync(WorldListEntitiesRequest request, OperationContext context)
        {
            if (request.Depth < 0 || request.MaxEntities <= 0)
            {
                throw new OperationException("--depth must be 0 or more and --max-entities must be positive.", OperationExitCode.InvalidArguments);
            }
            var byType = EntityListing.TypeMatcher(request.Type, factory); // 文書を開く前に型名を検証する(無駄な読み込みを避ける)
            var byName = EntityListing.NameContains(request.Name);

            LevelView view = await levels.ReadAsync(request.Asset, context.Cancellation).ConfigureAwait(true);
            EntityDocument document = view.Document;
            Entity? start = EntityListing.ResolveStart(document, factory?.Registry, request.Entity, "--entity");

            var entries = new List<LevelEntityEntry>();
            bool truncated = false;
            foreach (EntityListing.Visit visit in EntityListing.Walk(EntityListing.Roots(document, start), request.Depth))
            {
                Entity entity = visit.Entity;
                if (!byName(entity) || !byType(entity))
                {
                    continue;
                }
                if (entries.Count >= request.MaxEntities)
                {
                    truncated = true;
                    break;
                }
                entries.Add(new LevelEntityEntry((long)entity.Id.Value, entity.Name, (long)visit.Parent.Value, visit.Depth, visit.Path,
                    entity.DerivedFrom != null,
                    entity.Components.Select(c => new ComponentDto((long)c.Id.Value, c.Type.Name, request.Components ? EntityListing.ToNode(c) : null)).ToArray()));
            }
            bool filtered = !string.IsNullOrWhiteSpace(request.Type) || request.Name is { Length: > 0 };
            return new WorldListEntitiesResponse(view.VirtualPath, EntityListing.CountAll(document), truncated, filtered, view.SwitchedLevel,
                levels.HostName, entries);
        }
    }

    /// <summary>
    /// <c>world.find-entity</c>(Docs/Design/Operations.md §6f.4。C# の `World.Find`)。一致した個体の id・名前・経路・コンポーネントの型だけを返す。
    /// 文書の選び方と走査は <see cref="WorldListEntitiesHandler"/> と同じ。読むだけ。
    /// </summary>
    internal sealed class WorldFindEntityHandler(LevelEditing levels, EntityFactory? factory = null)
        : IOperationHandler<WorldFindEntityRequest, WorldFindEntityResponse>
    {
        public async Task<WorldFindEntityResponse> HandleAsync(WorldFindEntityRequest request, OperationContext context)
        {
            if (string.IsNullOrWhiteSpace(request.Query))
            {
                throw new OperationException("query is required (use * for every entity).", OperationExitCode.InvalidArguments)
                    { Hint = "Pass a name (substring), a glob (Lamp*, ?un) or * with --type / --in." };
            }
            if (request.Max <= 0)
            {
                throw new OperationException("--max must be positive.", OperationExitCode.InvalidArguments);
            }
            var byType = EntityListing.TypeMatcher(request.Type, factory);
            var byName = EntityListing.NameQuery(request.Query.Trim());

            LevelView view = await levels.ReadAsync(request.Asset, context.Cancellation).ConfigureAwait(true);
            EntityDocument document = view.Document;
            Entity? start = EntityListing.ResolveStart(document, factory?.Registry, request.In, "--in");

            var found = new List<FoundEntity>();
            int total = 0;
            foreach (EntityListing.Visit visit in EntityListing.Walk(EntityListing.Roots(document, start), maxDepth: 0))
            {
                Entity entity = visit.Entity;
                if (!byName(entity) || !byType(entity))
                {
                    continue;
                }
                total++; // 上限を超えた分も数える(呼び手が --max を上げる判断に要る)
                if (found.Count < request.Max)
                {
                    found.Add(new FoundEntity($"e{entity.Id.Value}", (long)entity.Id.Value, entity.Name, visit.Path,
                        entity.Components.Select(c => c.Type.Name).ToArray()));
                }
            }
            return new WorldFindEntityResponse(view.VirtualPath, total, total > found.Count, view.SwitchedLevel, levels.HostName, found);
        }
    }

    /// <summary>
    /// <c>entity.describe</c>(Docs/Design/Operations.md §6f.4。C# の `Entity.Name` / `Parent` / `Children` / `GetComponent`)。
    /// 文書の選び方は <see cref="WorldListEntitiesHandler"/> と同じ。<c>object</c> がエンティティ以外なら引数エラー。読むだけ。
    /// </summary>
    internal sealed class EntityDescribeHandler(LevelEditing levels, EntityFactory? factory = null)
        : IOperationHandler<EntityDescribeRequest, EntityDescribeResponse>
    {
        public async Task<EntityDescribeResponse> HandleAsync(EntityDescribeRequest request, OperationContext context)
        {
            if (string.IsNullOrWhiteSpace(request.Object))
            {
                throw new OperationException("object is required (e<id> or a name path such as Root/Lamp).", OperationExitCode.InvalidArguments)
                    { Hint = "Find entities with world.find-entity; the asset itself is described by assets.describe." };
            }
            LevelView view = await levels.ReadAsync(request.Asset, context.Cancellation).ConfigureAwait(true);
            Entity entity = EntityListing.ResolveStart(view.Document, factory?.Registry, request.Object, "object")
                ?? throw new OperationException("object must name an entity.", OperationExitCode.InvalidArguments);
            return new EntityDescribeResponse(view.VirtualPath, EntityListing.Describe(view.Document, entity), view.SwitchedLevel, levels.HostName);
        }
    }
}
