using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>level.entity.list</c>(Docs/Design/SceneEditModel.md §5)。zen.exe とエディタが同じこれを使う。どの文書を読むかは
    /// <see cref="LevelEditing.ReadAsync"/> だけが知る(開いていれば開いている文書、そうでなければ開く)。走査は <c>world.list-entities</c> と同じ
    /// <see cref="EntityListing"/>(段 5 で <c>world.list-entities</c> の別名にする)。読むだけ。
    /// </summary>
    internal sealed class LevelEntityListHandler(LevelEditing levels, EntityFactory? factory = null)
        : IOperationHandler<LevelEntityListRequest, LevelEntityListResponse>
    {
        public async Task<LevelEntityListResponse> HandleAsync(LevelEntityListRequest request, OperationContext context)
        {
            if (request.Depth < 0 || request.MaxEntities <= 0)
            {
                throw new OperationException("--depth must be 0 or more and --max-entities must be positive.", OperationExitCode.InvalidArguments);
            }
            var byType = EntityListing.TypeMatcher(request.Type, factory);
            var byName = EntityListing.NameContains(request.Name);

            LevelView view = await levels.ReadAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            EntityDocument document = view.Document;

            Entity? start = null;
            if (request.Entity is { } startId)
            {
                if (!document.Index.TryGetEntity(new EntityId((ulong)startId), out start))
                {
                    throw new OperationException($"Entity {startId} not found in {view.VirtualPath}.", OperationExitCode.InvalidArguments)
                        { Hint = "Run without --entity to list the whole level." };
                }
            }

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
            return new LevelEntityListResponse(view.VirtualPath, EntityListing.CountAll(document), truncated, view.IsOpenInEditor, view.HasUnloadedExtensions,
                filtered, levels.HostName, entries);
        }
    }
}
