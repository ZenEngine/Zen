using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>level.set</c>(Docs/Design/SceneEditModel.md §4)。zen.exe とエディタが同じこれを使う = 1 操作 1 本。
    /// 検証(<see cref="PropertyValuePatch"/> を複製に当てる)→ 成功したときだけ文書の編集入口(<see cref="SetComponentValuesChange"/>)→ 確定。
    /// どの文書へ当たり、どう保存されるかは <see cref="IEntityAssetEditHost"/> の実装だけが知る。
    /// </summary>
    internal sealed class LevelSetHandler(IEntityAssetEditHost levels, TypeRegistry? registry = null)
        : IOperationHandler<LevelSetRequest, LevelSetResponse>
    {
        private const string DumpHint = "Run `zen level entity list <level> --entity <id> --components` to see the component ids, field names and value forms.";

        public async Task<LevelSetResponse> HandleAsync(LevelSetRequest request, OperationContext context)
        {
            JsonObject values = ParseValues(request.Values);
            TypeRegistry schema = AssetsValueFiles.RequireRegistry(registry);
            EntityAssetEdit edit = await levels.OpenAsync(request.Level, context.Cancellation).ConfigureAwait(true);
            // ここから確定までは await しない(エディタでは UI スレッドの 1 区間で検査 → 適用 → 確定)。
            EntityDocument document = edit.Document;
            if (!document.Index.TryGetEntity(new EntityId((ulong)request.Entity), out Entity entity))
            {
                throw new OperationException($"Entity {request.Entity} not found in {edit.VirtualPath}.", OperationExitCode.InvalidArguments)
                    { Hint = DumpHint };
            }
            ComponentInstance component = ResolveComponent(entity, request.Component);

            var working = (StructValue)component.Values.Clone();
            PropertyValuePatch.Result result = PropertyValuePatch.Apply(schema, schema.GetAllFields(component.Type), working, values);
            if (!result.Validated)
            {
                foreach (string error in result.Errors)
                {
                    context.Error(error);
                }
                throw new OperationException("validation failed: " + string.Join("; ", result.Errors), OperationExitCode.InvalidArguments)
                    { Hint = DumpHint };
            }

            var fields = new Dictionary<string, OperationFieldChange>(StringComparer.Ordinal);
            foreach (PropertyValuePatch.FieldChange change in result.Changes)
            {
                fields[change.Path] = new OperationFieldChange(change.Before, change.After);
            }
            bool wouldChange = fields.Count > 0;
            string path = $"{edit.VirtualPath}:{entity.Name}#{entity.Id.Value}/{component.Type.Name}#{component.Id.Value}";
            var operationChange = new OperationChange(wouldChange, [new OperationChangeEntry("component", path, fields)]);

            bool applied = false;
            bool saved = false;
            if (!request.DryRun && wouldChange)
            {
                edit.Apply(new ISceneChange[] { new SetComponentValuesChange(entity.Id, component, working) }, "Set Component Values");
                applied = true;
                saved = await edit.CommitAsync(!request.NoSave, context.Cancellation).ConfigureAwait(true);
            }
            return new LevelSetResponse(edit.VirtualPath, (long)entity.Id.Value, entity.Name, (long)component.Id.Value,
                component.Type.Name, applied, saved, edit.IsOpenInEditor, levels.Name, operationChange);
        }

        /// <summary>id(数字)か型名(その型がエンティティに 1 個だけのとき)。</summary>
        internal static ComponentInstance ResolveComponent(Entity entity, string selector)
        {
            string available = string.Join(", ", entity.Components.Select(c => $"{c.Type.Name}#{c.Id.Value}"));
            if (ulong.TryParse(selector, out ulong id))
            {
                return entity.Components.FirstOrDefault(c => c.Id.Value == id)
                    ?? throw new OperationException($"Component {id} is not on entity {entity.Name} (components: {available}).", OperationExitCode.InvalidArguments)
                        { Hint = DumpHint };
            }
            ComponentInstance[] matches = entity.Components.Where(c => string.Equals(c.Type.Name, selector, StringComparison.Ordinal)).ToArray();
            return matches.Length switch
            {
                1 => matches[0],
                0 => throw new OperationException($"No {selector} on entity {entity.Name} (components: {available}).", OperationExitCode.InvalidArguments)
                    { Hint = DumpHint },
                _ => throw new OperationException($"Entity {entity.Name} has {matches.Length} components of type {selector}; pass the component id instead (components: {available}).", OperationExitCode.InvalidArguments)
                    { Hint = DumpHint },
            };
        }

        private static JsonObject ParseValues(string text)
        {
            JsonNode? node;
            try
            {
                node = JsonNode.Parse(text);
                RejectDuplicateKeys(node);
            }
            catch (Exception e) when (e is JsonException or ArgumentException)
            {
                throw new OperationException($"values is not valid JSON: {e.Message}", OperationExitCode.InvalidArguments)
                    { Hint = "Pass a JSON object such as {\"_intensity\": 5}." };
            }
            return node as JsonObject
                ?? throw new OperationException("values must be a JSON object", OperationExitCode.InvalidArguments)
                    { Hint = "Pass a JSON object such as {\"_intensity\": 5}." };
        }

        // JsonObject は中身を初めて列挙したときに重複キーで ArgumentException を投げる。適用の途中でなく、ここで引数エラーにする。
        private static void RejectDuplicateKeys(JsonNode? node)
        {
            switch (node)
            {
                case JsonObject obj:
                    foreach (KeyValuePair<string, JsonNode?> entry in obj)
                    {
                        RejectDuplicateKeys(entry.Value);
                    }
                    break;
                case JsonArray array:
                    foreach (JsonNode? item in array)
                    {
                        RejectDuplicateKeys(item);
                    }
                    break;
            }
        }
    }
}
