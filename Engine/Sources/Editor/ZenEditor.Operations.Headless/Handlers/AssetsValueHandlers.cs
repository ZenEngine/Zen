using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.ScriptData;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>assets.set の共通部。読みは <see cref="AssetReading"/> / <see cref="AssetObjects"/>。</summary>
    internal static class AssetsValueFiles
    {
        public static TypeRegistry RequireRegistry(TypeRegistry? registry) => AssetObjects.RequireSchema(registry);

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

    /// <summary>
    /// assets.describe: アセット本体または <c>object</c> の項目(型・制約・既定値・今の値)。どのアセットも <see cref="AssetReading"/> で開き
    /// (レベルは開いている文書・他は共有実体)、<see cref="AssetObjects"/> が型ごとの「読める面」を出す。読むだけ。
    /// </summary>
    internal sealed class AssetsDescribeHandler(AssetReading reading, TypeRegistry? registry = null)
        : IOperationHandler<AssetsDescribeRequest, AssetsDescribeResponse>
    {
        public async Task<AssetsDescribeResponse> HandleAsync(AssetsDescribeRequest request, OperationContext context)
        {
            AssetView view = await reading.ReadAsync(request.Path, context.Cancellation).ConfigureAwait(true);
            ReadableObject target = AssetObjects.Resolve(view, registry, request.Object);
            IReadOnlyList<AssetFieldDto> fields = target.Field != null
                ? [Dto(PropertyDescriptions.Describe(target.Registry!, target.Field.Leaf, target.Field.Type, target.Field.Value, target.FieldDefault))]
                : target.Registry != null
                    ? PropertyDescriptions.Describe(target.Registry, target.Fields, target.Current, target.Defaults).Select(Dto).ToList()
                    : [];
            EntityDescription? entity = target.Kind == ReadableObject.KindEntity && target.Entity != null && view.Document != null
                ? EntityListing.Describe(view.Document, target.Entity)
                : null;
            return new AssetsDescribeResponse(view.VirtualPath, view.TypeName, target.Class, target.Target.Canonical, target.Kind, fields, entity, view.SwitchedLevel);
        }

        private static AssetFieldDto Dto(PropertyDescriptions.FieldInfo f) =>
            new(f.Name, f.Type, f.Default, f.Value, f.Min, f.Max, f.Units, f.Choices, f.AssetType, f.ReadOnly);
    }

    /// <summary>assets.get: 今の値(JSON)。本体・コンポーネントは全項目のオブジェクト、フィールドはその値。エンティティは値を持たない(引数エラー)。読むだけ。</summary>
    internal sealed class AssetsGetHandler(AssetReading reading, TypeRegistry? registry = null)
        : IOperationHandler<AssetsGetRequest, AssetsGetResponse>
    {
        public async Task<AssetsGetResponse> HandleAsync(AssetsGetRequest request, OperationContext context)
        {
            AssetView view = await reading.ReadAsync(request.Path, context.Cancellation).ConfigureAwait(true);
            ReadableObject target = AssetObjects.Resolve(view, registry, request.Object);
            if (target.Kind == ReadableObject.KindEntity)
            {
                throw new OperationException($"'{request.Object}' is an entity; an entity has no values of its own", OperationExitCode.InvalidArguments)
                    { Hint = $"Use entity.describe (or assets.describe) for its name, parent, children and components, or point at a component: {target.Target.Canonical}/type/<Type>." };
            }
            JsonNode? value = target.Field != null
                ? PropertyDescriptions.ToNode(target.Field.Value) ?? PropertyDescriptions.ToNode(target.FieldDefault)
                : PropertyDescriptions.ToJson(target.Fields, target.Current, target.Defaults);
            return new AssetsGetResponse(view.VirtualPath, target.Target.Canonical, value);
        }
    }

    /// <summary>
    /// assets.set: 検証 → 適用 → 確定(<see cref="AssetEditing"/>)。エディタでは開いている実体へ当てて dirty・Undo 1 段・保存。
    /// 開いているタブは値を取り直さない(段階 1 の既知の制約 = reloaded.editor は "stale-if-open")。
    /// ScriptData はスキーマの値(<see cref="ScriptDataValueOperations"/>)、それ以外のアセットは本体の [ZnProperty](詳細パネルと同じ面 =
    /// <see cref="ConfigReflector"/>)へ <see cref="PropertyValuePatch"/> で当てる(Operations.md §6f 段 3 の本体の部分。<c>object</c> は未)。
    /// </summary>
    internal sealed class AssetsSetHandler(AssetEditing editing, TypeRegistry? registry = null)
        : IOperationHandler<AssetsSetRequest, AssetsSetResponse>
    {
        private static readonly AssetOpenOptions Open = new() { Kind = "The" };

        public async Task<AssetsSetResponse> HandleAsync(AssetsSetRequest request, OperationContext context)
        {
            JsonObject values = AssetsValueFiles.ParseValues(request.Values);
            AssetEdit<Asset> edit = await editing.OpenAsync<Asset>(request.Path, Open, context.Cancellation).ConfigureAwait(true);
            if (edit.Asset is not ScriptDataAsset asset)
            {
                return await SetReflectedAsync(edit, values, request, context).ConfigureAwait(true);
            }
            TypeRegistry reg = AssetsValueFiles.RequireRegistry(registry);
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
                return new AssetsSetResponse(request.Path, new AssetsSetStages(true, false, "n/a", false, "n/a", "n/a"), [], change, editing.HostName);
            }
            bool editor = editing.HostName == OperationHosts.Editor;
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
                [], change, editing.HostName);
        }

        /// <summary>
        /// ScriptData 以外のアセット本体: [ZnProperty] の面(<see cref="ConfigReflector.BuildSchema"/> = assets.describe と同じ項目)へ JSON を当てる。
        /// 複製に当てて検証し、通ったときだけ実体へ書く(Undo = 前の値を書き戻す)。
        /// </summary>
        private async Task<AssetsSetResponse> SetReflectedAsync(AssetEdit<Asset> edit, JsonObject values, AssetsSetRequest request, OperationContext context)
        {
            Asset asset = edit.Asset;
            ConfigSchema schema = ConfigReflector.BuildSchema(asset.GetType());
            StructValue before = ConfigReflector.ReadValues(asset);
            var working = (StructValue)before.Clone();
            PropertyValuePatch.Result result = PropertyValuePatch.Apply(schema.Registry, schema.Root.Fields, working, values);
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
            foreach (PropertyValuePatch.FieldChange c in result.Changes)
            {
                fields[c.Path] = new OperationFieldChange(c.Before, c.After);
            }
            bool wouldChange = fields.Count > 0;
            var change = new OperationChange(wouldChange, [new OperationChangeEntry("asset", request.Path, fields)]);
            if (request.DryRun)
            {
                return new AssetsSetResponse(request.Path, new AssetsSetStages(true, false, "n/a", false, "n/a", "n/a"), [], change, editing.HostName);
            }
            bool editor = editing.HostName == OperationHosts.Editor;
            ConfigReflector.WriteValues(asset, working);
            bool saved = await edit.CommitAsync(new AssetCommit("Set Asset Values (operation)")
            {
                Save = !request.NoSave,
                Undo = () => ConfigReflector.WriteValues(asset, before),
                Redo = () => ConfigReflector.WriteValues(asset, working),
            }, context.Cancellation).ConfigureAwait(true);
            // 派生物(cook の成果・サムネイル)は次の cook / 再読込で作り直される(値の変更で資産の中身が変わる = スタンプが変わる)。
            return new AssetsSetResponse(request.Path,
                new AssetsSetStages(true, true, editor ? "entry" : "n/a", saved, editor ? "stale-if-open" : "n/a", saved ? "pending" : "n/a"),
                [], change, editing.HostName);
        }
    }
}
