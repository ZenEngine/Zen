using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>level.entity.list</c>(Docs/Design/SceneEditModel.md §5)。zen.exe とエディタが同じこれを使う。どの文書を読むかは
    /// <see cref="IEntityAssetEditHost.ReadAsync"/> だけが知る(エディタで開いていれば開いている文書、そうでなければファイル)。読むだけ。
    /// </summary>
    internal sealed class LevelEntityListHandler(IEntityAssetEditHost levels, EntityFactory? factory = null)
        : IOperationHandler<LevelEntityListRequest, LevelEntityListResponse>
    {
        public async Task<LevelEntityListResponse> HandleAsync(LevelEntityListRequest request, OperationContext context)
        {
            if (request.Depth < 0 || request.MaxEntities <= 0)
            {
                throw new OperationException("--depth must be 0 or more and --max-entities must be positive.", OperationExitCode.InvalidArguments);
            }
            string? typeName = string.IsNullOrWhiteSpace(request.Type) ? null : request.Type.Trim();
            ZnClass? typeClass = null;
            if (typeName != null && factory != null)
            {
                // スキーマがあれば型名を検証し、派生型も拾う(例: LightComponent → DirectionalLightComponent)。
                typeClass = factory.Registry.FindClass(typeName)
                    ?? throw new OperationException($"unknown component type '{typeName}'", OperationExitCode.InvalidArguments)
                        { Hint = "Component type names: the editor's Add Component menu or the reflection schema." };
            }

            EntityAssetView view = await levels.ReadAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            EntityDocument document = view.Document;

            IEnumerable<(Entity Entity, EntityId Parent, string Path)> roots;
            if (request.Entity is { } startId)
            {
                if (!document.Index.TryGetEntity(new EntityId((ulong)startId), out Entity start))
                {
                    throw new OperationException($"Entity {startId} not found in {view.VirtualPath}.", OperationExitCode.InvalidArguments)
                        { Hint = "Run without --entity to list the whole level." };
                }
                roots = [(start, document.Index.ParentOf(start.Id), PathOf(document, start))];
            }
            else
            {
                roots = document.Asset.Entities.Select(e => (e, EntityId.None, e.Name));
            }

            var entries = new List<LevelEntityEntry>();
            bool truncated = false;
            foreach ((Entity entity, EntityId parent, string path) in roots)
            {
                if (!Walk(entity, parent, path, 0))
                {
                    break;
                }
            }
            int total = document.Asset.Entities.Sum(CountSubtree);
            bool filtered = typeName != null || request.Name is { Length: > 0 };
            return new LevelEntityListResponse(view.VirtualPath, total, truncated, view.IsOpenInEditor, view.HasUnloadedExtensions,
                filtered, levels.Name, entries);

            // 深さ優先・兄弟順。条件(名前・型)に合わない個体も子は辿る。上限に達したら false。
            bool Walk(Entity entity, EntityId parent, string path, int depth)
            {
                if (Matches(entity))
                {
                    if (entries.Count >= request.MaxEntities)
                    {
                        truncated = true;
                        return false;
                    }
                    entries.Add(new LevelEntityEntry((long)entity.Id.Value, entity.Name, (long)parent.Value, depth, path,
                        entity.DerivedFrom != null,
                        entity.Components.Select(c => new ComponentDto((long)c.Id.Value, c.Type.Name, request.Components ? ToNode(c) : null)).ToArray()));
                }
                if (request.Depth != 0 && depth >= request.Depth)
                {
                    return true;
                }
                foreach (Entity child in entity.Children)
                {
                    if (!Walk(child, entity.Id, path + "/" + child.Name, depth + 1))
                    {
                        return false;
                    }
                }
                return true;
            }

            bool Matches(Entity entity)
            {
                if (request.Name is { Length: > 0 } name && !entity.Name.Contains(name, StringComparison.OrdinalIgnoreCase))
                {
                    return false;
                }
                if (typeName == null)
                {
                    return true;
                }
                return entity.Components.Any(c => typeClass != null && factory != null
                    ? factory.DerivesFrom(c.Type, typeClass.Name)
                    : string.Equals(c.Type.Name, typeName, StringComparison.Ordinal));
            }
        }

        private static int CountSubtree(Entity entity) => 1 + entity.Children.Sum(CountSubtree);

        private static string PathOf(EntityDocument document, Entity entity)
        {
            var names = new List<string> { entity.Name };
            for (EntityId cursor = document.Index.ParentOf(entity.Id); cursor.IsValid; cursor = document.Index.ParentOf(cursor))
            {
                names.Add(document.Index.TryGetEntity(cursor, out Entity parent) ? parent.Name : $"#{cursor.Value}");
            }
            names.Reverse();
            return string.Join("/", names);
        }

        private static JsonNode? ToNode(ComponentInstance component)
        {
            try
            {
                return JsonNode.Parse(PropertyValueJson.Export(component.Values));
            }
            catch (Exception ex) when (ex is System.Text.Json.JsonException or InvalidOperationException)
            {
                return null;
            }
        }
    }
}
