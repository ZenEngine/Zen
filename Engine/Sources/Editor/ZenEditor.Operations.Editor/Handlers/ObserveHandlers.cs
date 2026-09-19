using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Operations.Editor.Handlers
{
    /// <summary><c>log.tail</c>(ILogService はスレッドセーフなので Any)。</summary>
    internal sealed class LogTailHandler(ILogService log) : IOperationHandler<LogTailRequest, LogTailResponse>
    {
        public Task<LogTailResponse> HandleAsync(LogTailRequest request, OperationContext context)
        {
            LogLevel min = LogLevel.Trace;
            if (!string.IsNullOrEmpty(request.MinLevel) && !Enum.TryParse(request.MinLevel, ignoreCase: true, out min))
            {
                throw new OperationException($"Unknown level '{request.MinLevel}' (trace|debug|info|warning|error|fatal).", OperationExitCode.InvalidArguments);
            }
            int count = Math.Clamp(request.Count, 1, 2000);

            IEnumerable<LogEntry> filtered = log.Snapshot().Where(e => e.Level >= min);
            if (!string.IsNullOrEmpty(request.Source))
            {
                filtered = filtered.Where(e => string.Equals(e.Source, request.Source, StringComparison.OrdinalIgnoreCase));
            }
            if (!string.IsNullOrEmpty(request.Category))
            {
                filtered = filtered.Where(e => e.Category.Contains(request.Category, StringComparison.OrdinalIgnoreCase));
            }
            LogEntry[] all = filtered.ToArray();
            LogEntryDto[] tail = all.Skip(Math.Max(0, all.Length - count))
                .Select(e => new LogEntryDto(e.Time, e.Level.ToString(), e.Category, e.Source, e.Message))
                .ToArray();
            return Task.FromResult(new LogTailResponse(all.Length, tail));
        }
    }

    /// <summary><c>assets.find</c>(索引はスレッドセーフな snapshot 読み)。</summary>
    internal sealed class AssetsFindHandler(IAssetRegistry assets, IAssetTypeRegistry types)
        : IOperationHandler<AssetsFindRequest, AssetsFindResponse>
    {
        public Task<AssetsFindResponse> HandleAsync(AssetsFindRequest request, OperationContext context)
        {
            int limit = Math.Clamp(request.Limit, 1, 5000);
            var typeNames = new Dictionary<AssetTypeId, string>();
            string TypeName(AssetTypeId wireId)
            {
                if (!typeNames.TryGetValue(wireId, out string? name))
                {
                    name = types.TryGetTypeByWireId(wireId, out Type? t) && t != null && types.TryGetType(t, out AssetTypeDescriptor d)
                        ? d.DisplayName
                        : $"0x{wireId:X8}";
                    typeNames[wireId] = name;
                }
                return name;
            }

            var matches = new List<AssetDto>();
            int total = 0;
            foreach (AssetRecord record in assets.Enumerate())
            {
                context.Cancellation.ThrowIfCancellationRequested();
                if (request.Query.Length > 0 && !record.Path.Contains(request.Query, StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }
                string typeName = TypeName(record.TypeId);
                if (!string.IsNullOrEmpty(request.Type) && !string.Equals(typeName, request.Type, StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }
                total++;
                if (matches.Count < limit)
                {
                    matches.Add(new AssetDto(record.Path, record.AssetId.ToString(), typeName));
                }
            }
            matches.Sort((a, b) => string.CompareOrdinal(a.Path, b.Path));
            return Task.FromResult(new AssetsFindResponse(total, matches));
        }
    }

    /// <summary><c>scene.dump</c>(EntityDocument は UI スレッド親和)。</summary>
    internal sealed class SceneDumpHandler(ISceneService scenes, IAssetRegistry assets)
        : IOperationHandler<SceneDumpRequest, SceneDumpResponse>
    {
        public Task<SceneDumpResponse> HandleAsync(SceneDumpRequest request, OperationContext context)
        {
            EntityDocument document = scenes.ActiveDocument
                ?? throw new OperationException("No scene is open in the editor.");

            IReadOnlyList<Entity> roots;
            if (request.Entity is { } startId)
            {
                if (!document.Index.TryGetEntity(new EntityId((ulong)startId), out Entity start))
                {
                    throw new OperationException($"Entity {startId} not found in the active scene.", OperationExitCode.InvalidArguments);
                }
                roots = new[] { start };
            }
            else
            {
                roots = document.Asset.Entities;
            }

            string? scenePath = scenes.ActiveSceneId.IsValid && assets.TryGetAsset(scenes.ActiveSceneId, out AssetRecord record) ? record.Path : null;
            var builder = new SceneDumpBuilder(request.Depth <= 0 ? int.MaxValue : request.Depth, request.Components, Math.Max(1, request.MaxEntities));
            IReadOnlyList<EntityDto> dtos = builder.Build(roots);
            string sceneName = document.Asset.Name.Length > 0
                ? document.Asset.Name
                : scenePath != null ? System.IO.Path.GetFileNameWithoutExtension(scenePath) : "(unsaved)";
            return Task.FromResult(new SceneDumpResponse(scenePath, sceneName, document.Index.EntityCount, builder.Truncated, dtos));
        }
    }

    /// <summary>Entity ツリー → DTO(純関数。テスト可能)。</summary>
    internal sealed class SceneDumpBuilder(int maxDepth, bool includeComponents, int maxEntities)
    {
        private int _emitted;

        public bool Truncated { get; private set; }

        public IReadOnlyList<EntityDto> Build(IReadOnlyList<Entity> roots) => Build(roots, 1);

        private IReadOnlyList<EntityDto> Build(IReadOnlyList<Entity> entities, int depth)
        {
            var list = new List<EntityDto>(entities.Count);
            foreach (Entity entity in entities)
            {
                if (_emitted >= maxEntities)
                {
                    Truncated = true;
                    break;
                }
                _emitted++;
                IReadOnlyList<EntityDto> children;
                if (entity.Children.Count == 0)
                {
                    children = Array.Empty<EntityDto>();
                }
                else if (depth >= maxDepth)
                {
                    Truncated = true;
                    children = Array.Empty<EntityDto>();
                }
                else
                {
                    children = Build(entity.Children, depth + 1);
                }
                IReadOnlyList<ComponentDto>? components = includeComponents
                    ? entity.Components.Select(c => new ComponentDto((long)c.Id.Value, c.Type.Name, ToNode(c))).ToArray()
                    : null;
                list.Add(new EntityDto((long)entity.Id.Value, entity.Name, entity.Components.Count, components, children));
            }
            return list;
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

    /// <summary><c>selection.get</c>(選択サービスは UI スレッド)。</summary>
    internal sealed class SelectionGetHandler(ISelectionService selection)
        : IOperationHandler<SelectionGetRequest, SelectionGetResponse>
    {
        public Task<SelectionGetResponse> HandleAsync(SelectionGetRequest request, OperationContext context)
        {
            SelectedItemDto[] items = selection.Selection.Select(payload => payload switch
            {
                Entity e => new SelectedItemDto("entity", (long)e.Id.Value, e.Name),
                AssetRecord r => new SelectedItemDto("asset", null, r.Path),
                _ => new SelectedItemDto(payload.GetType().Name, null, payload.ToString() ?? string.Empty),
            }).ToArray();
            return Task.FromResult(new SelectionGetResponse(items));
        }
    }
}
