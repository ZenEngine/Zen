using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection;
using ZenEditor.ScriptData;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>assets.describe / get / set の headless 実装(ファイル直読み・直書き。エディタが生きていれば set はエディタへ委譲される)。</summary>
    internal static class AssetsValueFiles
    {
        public static (ScriptDataAsset Asset, string RealPath, AssetFileHeader Header) Read(IContentMount mount, AssetSerializer serializer, string assetPath)
        {
            if (!mount.TryResolve(assetPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                throw new OperationException($"asset not found: {assetPath}", OperationExitCode.InvalidArguments)
                    { Hint = "Use assets.find to look up the virtual path." };
            }
            if (serializer.Read(real) is not ScriptDataAsset asset)
            {
                throw new OperationException($"not a ScriptData asset: {assetPath} (only ScriptData values can be described/edited in stage 1)", OperationExitCode.InvalidArguments);
            }
            return (asset, real, header);
        }

        public static TypeRegistry RequireRegistry(TypeRegistry? registry)
        {
            if (registry == null)
            {
                throw new OperationException("the script schema is not available (reflection schema file missing)")
                    { Hint = "Start the editor once (or run the runtime with --run=SchemaDump) so Saved/Schema is generated, then retry." };
            }
            return registry;
        }

        public static ZnClass RequireClass(TypeRegistry registry, ScriptDataAsset asset, string path)
        {
            ZnClass? cls = ScriptDataValueOperations.ResolveClass(registry, asset.TypeName, out string error);
            return cls ?? throw new OperationException($"{path}: {error}") { Hint = "Build the game scripts (Scripts.Build) so the class appears in the schema." };
        }

        public static OperationChange ToChange(string path, IReadOnlyList<ScriptDataValueOperations.FieldChange> changes, bool wouldChange)
        {
            var fields = new Dictionary<string, OperationFieldChange>(StringComparer.Ordinal);
            foreach (ScriptDataValueOperations.FieldChange c in changes)
            {
                fields[c.Name] = new OperationFieldChange(c.Before, c.After);
            }
            return new OperationChange(wouldChange, [new OperationChangeEntry("asset", path, fields)]);
        }

        public static JsonObject ParseValues(string text)
        {
            JsonNode? node;
            try
            {
                node = JsonNode.Parse(text);
            }
            catch (System.Text.Json.JsonException e)
            {
                throw new OperationException($"values is not valid JSON: {e.Message}", OperationExitCode.InvalidArguments)
                    { Hint = "Pass a JSON object such as {\"Acceleration\": 14}." };
            }
            return node as JsonObject
                ?? throw new OperationException("values must be a JSON object", OperationExitCode.InvalidArguments) { Hint = "Pass a JSON object such as {\"Acceleration\": 14}." };
        }
    }

    internal sealed class AssetsDescribeHandler(IContentMount mount, AssetSerializer serializer, TypeRegistry? registry = null)
        : IOperationHandler<AssetsDescribeRequest, AssetsDescribeResponse>
    {
        public Task<AssetsDescribeResponse> HandleAsync(AssetsDescribeRequest request, OperationContext context)
        {
            (ScriptDataAsset asset, _, _) = AssetsValueFiles.Read(mount, serializer, request.Path);
            TypeRegistry reg = AssetsValueFiles.RequireRegistry(registry);
            ZnClass cls = AssetsValueFiles.RequireClass(reg, asset, request.Path);
            var fields = ScriptDataValueOperations.Describe(reg, cls, asset.Values)
                .Select(f => new AssetFieldDto(f.Name, f.Type, f.Default, f.Value, f.Min, f.Max, f.Units, f.Choices, f.AssetType, f.ReadOnly))
                .ToList();
            return Task.FromResult(new AssetsDescribeResponse(request.Path, "Zen.ScriptData", cls.Name, fields));
        }
    }

    internal sealed class AssetsGetHandler(IContentMount mount, AssetSerializer serializer, TypeRegistry? registry = null)
        : IOperationHandler<AssetsGetRequest, AssetsGetResponse>
    {
        public Task<AssetsGetResponse> HandleAsync(AssetsGetRequest request, OperationContext context)
        {
            (ScriptDataAsset asset, _, _) = AssetsValueFiles.Read(mount, serializer, request.Path);
            TypeRegistry reg = AssetsValueFiles.RequireRegistry(registry);
            ZnClass cls = AssetsValueFiles.RequireClass(reg, asset, request.Path);
            JsonNode? value = ScriptDataValueOperations.Get(reg, cls, asset.Values, request.Field, out bool found);
            if (!found)
            {
                throw new OperationException($"{request.Path}: unknown field '{request.Field}'", OperationExitCode.InvalidArguments)
                    { Hint = "Run assets.describe to see the field names." };
            }
            return Task.FromResult(new AssetsGetResponse(request.Path, request.Field, value));
        }
    }

    /// <summary>
    /// assets.set: 検証 → 適用 → 確定(<see cref="IAssetEditHost"/>)。エディタでは開いている実体へ当てて dirty・Undo 1 段・保存。
    /// 開いているタブは値を取り直さない(段階 1 の既知の制約 = reloaded.editor は "stale-if-open")。
    /// </summary>
    internal sealed class AssetsSetHandler(IAssetEditHost host, TypeRegistry? registry = null)
        : IOperationHandler<AssetsSetRequest, AssetsSetResponse>
    {
        private static readonly AssetOpenOptions Open = new() { Kind = "ScriptData", AllowOpenSession = true };

        public async Task<AssetsSetResponse> HandleAsync(AssetsSetRequest request, OperationContext context)
        {
            JsonObject values = AssetsValueFiles.ParseValues(request.Values);
            TypeRegistry reg = AssetsValueFiles.RequireRegistry(registry);
            AssetEdit<ScriptDataAsset> edit = await host.OpenAsync<ScriptDataAsset>(request.Path, Open, context.Cancellation).ConfigureAwait(true);
            ScriptDataAsset asset = edit.Asset;
            ZnClass cls = AssetsValueFiles.RequireClass(reg, asset, request.Path);

            ScriptDataValueOperations.ApplyResult result = ScriptDataValueOperations.Apply(reg, cls, asset.Values, values);
            if (!result.Validated)
            {
                foreach (string error in result.Errors)
                {
                    context.Error(error);
                }
                throw new OperationException("validation failed: " + string.Join("; ", result.Errors), OperationExitCode.InvalidArguments)
                    { Hint = "Run assets.describe to see the field types, ranges and choices." };
            }
            OperationChange change = AssetsValueFiles.ToChange(request.Path, result.Changes, result.Changes.Count > 0);
            if (request.DryRun)
            {
                return new AssetsSetResponse(request.Path, new AssetsSetStages(true, false, "n/a", false, "n/a", "n/a"), [], change, host.Name);
            }
            bool editor = host.Name == OperationHosts.Editor;
            byte[] before = asset.Values;
            byte[] after = result.Encoded!;
            asset.SetValues(after);
            bool saved = await edit.CommitAsync(new AssetCommit("Set Asset Values (operation)")
            {
                Save = !request.NoSave,
                Undo = () => asset.SetValues(before),
                Redo = () => asset.SetValues(after),
            }, context.Cancellation).ConfigureAwait(true);
            // Play 中の ScriptData は共有インスタンス(読み取り専用)なので、ランタイムへは次の game.reset で反映される(§8.3)。
            // headless: 再読込の相手はいない(次の cook / エディタ起動で読まれる)。
            return new AssetsSetResponse(request.Path,
                new AssetsSetStages(true, true, editor ? "entry" : "n/a", saved, editor ? "stale-if-open" : "n/a", saved ? "pending" : "n/a"),
                [], change, host.Name);
        }
    }
}
