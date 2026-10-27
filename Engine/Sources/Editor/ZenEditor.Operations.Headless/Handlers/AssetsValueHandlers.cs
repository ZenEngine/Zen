using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json;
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
    /// <summary>値を書く op が受ける JSON の読み方(assets.set / level.set で同じ)。読みは <see cref="AssetReading"/> / <see cref="AssetObjects"/>。</summary>
    internal static class AssetsValues
    {
        public static TypeRegistry RequireRegistry(TypeRegistry? registry) => AssetObjects.RequireSchema(registry);

        /// <summary>JSON として読む(どの形でも)。壊れている・重複キーは引数エラー。</summary>
        public static JsonNode? ParseJson(string text, string exampleHint)
        {
            try
            {
                JsonNode? node = JsonNode.Parse(text);
                RejectDuplicateKeys(node);
                return node;
            }
            catch (Exception e) when (e is JsonException or ArgumentException)
            {
                throw new OperationException($"values is not valid JSON: {e.Message}", OperationExitCode.InvalidArguments) { Hint = exampleHint };
            }
        }

        /// <summary>JSON オブジェクトとして読む(本体・コンポーネントへの部分書き)。</summary>
        public static JsonObject ParseObject(string text, string exampleHint) =>
            ParseJson(text, exampleHint) as JsonObject
                ?? throw new OperationException("values must be a JSON object", OperationExitCode.InvalidArguments) { Hint = exampleHint };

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
    /// assets.set(Operations.md §6f.4): 検証 → 適用 → 確定。書く面は読みと同じ(<see cref="AssetObjects"/>: ScriptData = スクリプトのスキーマ、
    /// CLR のアセット = <see cref="ConfigReflector"/>、コンポーネント = 開いている文書)で、検証と変更の計算は 1 つ(<see cref="PropertyValuePatch"/>)。
    /// 書き戻しだけが型ごと: ScriptData = エンコードして <see cref="ScriptDataAsset.SetValues"/>、CLR = <see cref="ConfigReflector.WriteValues"/>
    /// (書いた項目だけ)、コンポーネント = <see cref="SetComponentValuesChange"/>(文書の Undo 1 段)。開いているタブは共有実体の変更に追従する
    /// (reloaded.editor は共有実体 = "stale-if-open"(詳細パネルが取り直す)、文書 = "live")。
    /// </summary>
    internal sealed class AssetsSetHandler(AssetWriting writing, TypeRegistry? registry = null)
        : IOperationHandler<AssetsSetRequest, AssetsSetResponse>
    {
        private const string ExampleHint = "Pass a JSON object such as {\"Acceleration\": 14}, or for one field (fields/<Field>) its value such as 14.";
        private const string DescribeHint = "Run assets.describe to see the field types, ranges and choices.";

        public async Task<AssetsSetResponse> HandleAsync(AssetsSetRequest request, OperationContext context)
        {
            JsonNode? value = AssetsValues.ParseJson(request.Values, ExampleHint);
            AssetEditView edit = await writing.OpenAsync(request.Path, context.Cancellation).ConfigureAwait(true);
            // ここから確定までは await しない(エディタではメインスレッドの 1 区間で検査 → 適用 → 確定)。
            AssetView view = edit.View;
            ReadableObject target = AssetObjects.Resolve(view, registry, request.Object);
            if (target.Kind == ReadableObject.KindEntity)
            {
                throw new OperationException($"'{request.Object}' is an entity; an entity has no values of its own", OperationExitCode.InvalidArguments)
                    { Hint = $"Point at a component ({target.Target.Canonical}/type/<Type>) to set its fields, or use world.* / entity.* to change the tree." };
            }
            // 書く面 = 本体かコンポーネント。1 項目を指したときは、その持ち主の面に項目の経路で包んだパッチを当てる(検証・変更の記録が同じ形になる)。
            ReadableObject owner = target.Field == null ? target : AssetObjects.Resolve(view, registry, OwnerOf(target));
            JsonObject patch = target.Field == null ? RequireObject(value) : Wrap(target.Field, value);
            TypeRegistry schema = AssetsValues.RequireRegistry(owner.Registry);
            if (view.Asset is EntityAsset && owner.Kind == ReadableObject.KindAsset)
            {
                // レベルも Prefab も本体(Name)は文書の Undo に乗らない(§6f.4)。Prefab は共有実体の経路に入るので、型で見る。
                throw new OperationException($"{view.VirtualPath}: the fields of a {view.TypeName} itself cannot be set by assets.set (only its entities' components)", OperationExitCode.InvalidArguments)
                    { Hint = "Point at a component: e<id>/type/<Type> or Root/Lamp/<Type>." };
            }
            if (edit.Level == null && view.Asset is not ScriptDataAsset)
            {
                // CLR の書き戻しは項目を値から組み直す。多相の列(マテリアルのノードなど)は組み直せず、適用は通っても Undo で落ちる。書く前に拒む。
                foreach (KeyValuePair<string, JsonNode?> item in patch)
                {
                    if (ConfigReflector.StructMember(view.Asset.GetType(), item.Key) is { } member && ConfigReflector.WriteBackProblem(member.Type) is { } problem)
                    {
                        throw new OperationException($"{view.VirtualPath}: '{item.Key}' cannot be set by assets.set: {problem}", OperationExitCode.InvalidArguments)
                            { Hint = "Use the asset's own operations (e.g. material.*) for this field." };
                    }
                }
            }

            // 面の今の値は既定値を重ねた完全な形(ScriptData は Decode、コンポーネントは生成時、CLR は ReadValues)。複製に当てて、通ったときだけ採用する。
            StructValue current = owner.Current ?? new StructValue();
            var working = (StructValue)current.Clone();
            PropertyValuePatch.Result result = PropertyValuePatch.Apply(schema, owner.Fields, working, patch, writing.References(view.Document));
            if (!result.Validated)
            {
                foreach (string error in result.Errors)
                {
                    context.Error(error);
                }
                throw new OperationException("validation failed: " + string.Join("; ", result.Errors), OperationExitCode.InvalidArguments) { Hint = DescribeHint };
            }
            var fields = new Dictionary<string, OperationFieldChange>(StringComparer.Ordinal);
            foreach (PropertyValuePatch.FieldChange change in result.Changes)
            {
                fields[change.Path] = new OperationFieldChange(change.Before, change.After);
            }
            string kind = owner.Kind == ReadableObject.KindComponent ? "component" : "asset";
            var operationChange = new OperationChange(fields.Count > 0, [new OperationChangeEntry(kind, view.VirtualPath, owner.Target.Canonical, fields)]);
            if (request.DryRun || fields.Count == 0)
            {
                return new AssetsSetResponse(view.VirtualPath, owner.Target.Canonical, new AssetsSetStages(true, false, "n/a", false, "n/a", "n/a"), [], operationChange, writing.HostName);
            }

            bool editor = writing.HostName == OperationHosts.Editor;
            bool saved;
            string undo;
            string reloadedEditor;
            if (edit.Level != null && owner.Target is ComponentTarget component)
            {
                edit.Level.Apply([new SetComponentValuesChange(component.Entity.Id, component.Component, working)], "Set Component Values");
                saved = await edit.Level.CommitAsync(!request.NoSave, context.Cancellation).ConfigureAwait(true);
                // 文書 = エディタが表示しているもの(SceneSync が流す)。どこにも開いていない Prefab を共有実体から組んで書いたなら戻す相手がいない。
                (undo, reloadedEditor) = edit.Level.IsOpenInEditor ? ("entry", "live") : ("n/a", "n/a");
            }
            else if (edit.Edit != null)
            {
                Action apply;
                Action revert;
                if (view.Asset is ScriptDataAsset script)
                {
                    ZnClass cls = ScriptDataValueOperations.ResolveClass(schema, script.TypeName, out _)!; // 面を作れた時点で解決済み
                    byte[] before = script.Values;
                    byte[] after = ScriptDataTypes.Encode(schema, cls, working);
                    apply = () => script.SetValues(after);
                    revert = () => script.SetValues(before);
                }
                else
                {
                    // 書いた項目(パッチの最上位の項目)だけを書き戻す。他のプロパティのセッターを呼ばない。
                    Asset asset = view.Asset;
                    StructValue before = Pick(current, owner.Fields, patch);
                    StructValue after = Pick(working, owner.Fields, patch);
                    apply = () => ConfigReflector.WriteValues(asset, after);
                    revert = () => ConfigReflector.WriteValues(asset, before);
                }
                try
                {
                    apply();
                }
                catch (Exception e) when (e is not OperationException)
                {
                    // 書き戻しの途中で落ちたら(検証を通ったのに CLR の変換が拒んだ)、共有実体に途中の値を残さない。
                    revert();
                    throw new OperationException($"{view.VirtualPath}: applying the values failed: {e.Message}") { Hint = DescribeHint };
                }
                saved = await edit.Edit.CommitAsync(new AssetCommit("Set Asset Values (operation)") { Save = !request.NoSave, Undo = revert, Redo = apply }, context.Cancellation).ConfigureAwait(true);
                (undo, reloadedEditor) = editor ? ("entry", "stale-if-open") : ("n/a", "n/a");
            }
            else
            {
                throw new InvalidOperationException($"{view.VirtualPath}: no way to commit a {owner.Kind} of a {view.TypeName}");
            }
            // Play 中の ScriptData は共有インスタンス(読み取り専用)なので、ランタイムへは次の game.reset で反映される(§8.3)。
            // headless: 再読込の相手はいない(次の cook / エディタ起動で読まれる)。
            return new AssetsSetResponse(view.VirtualPath, owner.Target.Canonical,
                new AssetsSetStages(true, true, undo, saved, reloadedEditor, saved ? "pending" : "n/a"), [], operationChange, writing.HostName);
        }

        private static JsonObject RequireObject(JsonNode? value) =>
            value as JsonObject ?? throw new OperationException("values must be a JSON object", OperationExitCode.InvalidArguments) { Hint = ExampleHint };

        /// <summary>1 項目を指したときの持ち主(本体 = 空、コンポーネント = <c>e&lt;id&gt;/c&lt;id&gt;</c>)。</summary>
        private static string OwnerOf(ReadableObject target) =>
            target.Target is FieldTarget field ? $"e{field.Entity.Id.Value}/c{field.Component.Id.Value}" : string.Empty;

        /// <summary>1 項目の値を、その経路で包んだパッチにする(<c>fields/Stats/Power</c> + 5 → <c>{"Stats": {"Power": 5}}</c>)。配列の要素は指せない(配列は丸ごと置き換える)。</summary>
        private static JsonObject Wrap(FieldPath field, JsonNode? value)
        {
            if (field.Segments.Any(s => s.EndsWith(']')))
            {
                throw new OperationException($"'{field.Canonical}': an array element cannot be set by itself", OperationExitCode.InvalidArguments)
                    { Hint = $"Set the whole array through its field: fields/{field.Segments[0].Split('[')[0]} [ … ]." };
            }
            JsonNode? inner = value?.DeepClone();
            for (int i = field.Segments.Count - 1; i >= 0; i--)
            {
                inner = new JsonObject { [field.Segments[i]] = inner };
            }
            return (JsonObject)inner!;
        }

        /// <summary>パッチの最上位の項目だけを持つ複製(書き戻しと Undo の単位)。</summary>
        private static StructValue Pick(StructValue source, IReadOnlyList<Property> fields, JsonObject patch)
        {
            var picked = new StructValue();
            foreach (string key in patch.Select(e => e.Key))
            {
                Property? field = fields.FirstOrDefault(f => f.MatchesName(key));
                if (field != null && source.Field(field.Name) is { } value)
                {
                    picked.Fields[field.Name] = value.Clone();
                }
            }
            return picked;
        }
    }
}
