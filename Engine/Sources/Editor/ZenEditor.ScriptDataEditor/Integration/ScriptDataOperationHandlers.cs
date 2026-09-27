using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection;
using ZenEditor.ScriptData;

namespace ZenEditor.ScriptDataEditor.Integration
{
    /// <summary>
    /// assets.set のエディタ側実装(AgentOperations.md §8.4: エディタが生きていれば書き込みはエディタが所有する)。
    /// IAssetManager のキャッシュ済みインスタンスへ適用 → dirty → 保存(--no-save でなければ)。開いているタブは値を
    /// 取り直さない(段階 1 の既知の制約 = reloaded.editor は "stale-if-open")。Undo の 1 エントリ化は ScriptData の
    /// ドキュメント登録簿が無いため未対応("n/a")。
    /// </summary>
    internal sealed class ScriptDataAssetsSetHandler(IContentMount mount, IAssetManager assets, TypeRegistry registry)
        : IOperationHandler<AssetsSetRequest, AssetsSetResponse>
    {
        public async Task<AssetsSetResponse> HandleAsync(AssetsSetRequest request, OperationContext context)
        {
            if (!mount.TryResolve(request.Path, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                throw new OperationException($"asset not found: {request.Path}", OperationExitCode.InvalidArguments) { Hint = "Use assets.find to look up the virtual path." };
            }
            AssetHandle<ScriptDataAsset> handle = await assets.LoadAssetAsync<ScriptDataAsset>(header.AssetId, context.Cancellation).ConfigureAwait(false);
            if (!assets.TryGet(handle, out ScriptDataAsset asset))
            {
                throw new OperationException($"not a ScriptData asset: {request.Path} (only ScriptData values can be edited in stage 1)", OperationExitCode.InvalidArguments);
            }
            ZnClass? cls = ScriptDataValueOperations.ResolveClass(registry, asset.TypeName, out string classError);
            if (cls == null)
            {
                throw new OperationException($"{request.Path}: {classError}") { Hint = "Build the game scripts (Scripts.Build) so the class appears in the schema." };
            }
            JsonNode? node;
            try
            {
                node = JsonNode.Parse(request.Values);
            }
            catch (System.Text.Json.JsonException e)
            {
                throw new OperationException($"values is not valid JSON: {e.Message}", OperationExitCode.InvalidArguments) { Hint = "Pass a JSON object such as {\"Acceleration\": 14}." };
            }
            if (node is not JsonObject values)
            {
                throw new OperationException("values must be a JSON object", OperationExitCode.InvalidArguments);
            }

            ScriptDataValueOperations.ApplyResult result = ScriptDataValueOperations.Apply(registry, cls, asset.Values, values);
            if (!result.Validated)
            {
                foreach (string error in result.Errors)
                {
                    context.Error(error);
                }
                throw new OperationException("validation failed: " + string.Join("; ", result.Errors), OperationExitCode.InvalidArguments)
                    { Hint = "Run assets.describe to see the field types, ranges and choices." };
            }
            var fields = new Dictionary<string, OperationFieldChange>(StringComparer.Ordinal);
            foreach (ScriptDataValueOperations.FieldChange c in result.Changes)
            {
                fields[c.Name] = new OperationFieldChange(c.Before, c.After);
            }
            var change = new OperationChange(result.Changes.Count > 0, [new OperationChangeEntry("asset", request.Path, fields)]);
            if (request.DryRun)
            {
                return new AssetsSetResponse(request.Path, new AssetsSetStages(true, false, "n/a", false, "n/a", "n/a"), [], change, "editor");
            }
            asset.SetValues(result.Encoded!);
            assets.MarkDirty(header.AssetId);
            bool saved = false;
            if (!request.NoSave)
            {
                await assets.SaveAsync(asset).ConfigureAwait(false);
                saved = true;
            }
            // Play 中の ScriptData は共有インスタンス(読み取り専用)なので、ランタイムへは次の game.reset で反映される(§8.3)。
            return new AssetsSetResponse(request.Path,
                new AssetsSetStages(true, true, "n/a", saved, "stale-if-open", saved ? "pending" : "n/a"), [], change, "editor");
        }
    }
}
