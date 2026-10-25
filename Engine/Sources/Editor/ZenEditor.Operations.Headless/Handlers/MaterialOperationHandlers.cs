using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Material;
using ZenEditor.Material.Authoring;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>material.* / mesh.set-materials が共有する、仮想パス・アセットの読み書き。</summary>
    internal sealed class MaterialOperationFiles(
        IContentStore content, IContentMount mount, IAssetRegistry registry, IAssetTypeRegistry types, AssetSerializer serializer, AssetEditing editing)
    {
        private const string Extension = ".znasset";

        public AssetSerializer Serializer => serializer;

        /// <summary>既存アセットの書き換えの確定の窓口(エディタでは開いている実体へ当てる)。</summary>
        public AssetEditing Editing => editing;

        /// <summary>仮想パスを正規化する(拡張子の補完)。</summary>
        public static string Normalize(string virtualPath)
        {
            string path = virtualPath.Trim().Replace('\\', '/');
            return path.EndsWith(Extension, StringComparison.OrdinalIgnoreCase) ? path : path + Extension;
        }

        public bool TryFind(string virtualPath, out AssetRecord record)
        {
            string path = Normalize(virtualPath);
            return registry.TryGetAsset(path, out record) || registry.TryGetAsset(virtualPath, out record);
        }

        public bool Exists(string virtualPath) =>
            mount.TryResolve(Normalize(virtualPath), out string real) && File.Exists(real);

        /// <summary>既存アセットを読む(無い・型違いは OperationException)。</summary>
        public (T Asset, string RealPath, AssetFileHeader Header) Read<T>(string virtualPath) where T : Asset
        {
            string path = Normalize(virtualPath);
            if (!mount.TryResolve(path, out string real) || !File.Exists(real) || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                throw new OperationException($"asset not found: {virtualPath}", OperationExitCode.InvalidArguments)
                    { Hint = "Use assets.find to look up the virtual path." };
            }
            if (serializer.Read(real) is not T asset)
            {
                throw new OperationException($"{virtualPath} is not a {typeof(T).Name}", OperationExitCode.InvalidArguments);
            }
            return (asset, real, header);
        }

        /// <summary>AssetId → アセット(親チェーンの遡上用)。</summary>
        public object? Load(AssetId id)
        {
            if (!registry.TryGetAsset(id, out AssetRecord record) || !mount.TryResolve(record.Path, out string real) || !File.Exists(real))
            {
                return null;
            }
            return serializer.Read(real);
        }

        public string? PathOf(AssetId id) => registry.TryGetAsset(id, out AssetRecord record) ? record.Path : null;

        /// <summary><see cref="JsonPropertyWriter.AssetResolver"/>: 仮想パス → AssetId(期待型の照合つき)。</summary>
        public AssetId? Resolve(string virtualPath, Type? expectedAssetType, out string? error)
        {
            error = null;
            if (!TryFind(virtualPath, out AssetRecord record))
            {
                error = $"asset not found: {virtualPath}";
                return null;
            }
            if (expectedAssetType != null && !IsA(record, expectedAssetType))
            {
                error = $"{virtualPath} is not a {expectedAssetType.Name}";
                return null;
            }
            return record.AssetId;
        }

        /// <summary>索引の型 ID が <paramref name="type"/>(またはその派生)か。</summary>
        public bool IsA(AssetRecord record, Type type) =>
            types.TryGetTypeByWireId(record.TypeId, out Type? actual) && actual != null && type.IsAssignableFrom(actual);

        /// <summary>マテリアルとして割り当てられる型(マテリアル/インスタンス。cook 産物はどちらも 'MATL')。</summary>
        public bool IsMaterialLike(AssetRecord record) => IsA(record, typeof(MaterialAsset)) || IsA(record, typeof(MaterialInstanceAsset));

        /// <summary>
        /// 既存なら同じ AssetId のまま置き換え(<see cref="AssetEditing.ReplaceAsync"/> = エディタはロード済みの実体も差し替える。
        /// 編集タブが開いていれば拒否)、無ければ新規作成(フォルダも作る)。書いた仮想パスを返す。
        /// </summary>
        public async Task<string> WriteAsync<T>(string virtualPath, T asset, AssetId id, string? editorMetadata, bool overwrite, OperationContext context) where T : Asset
        {
            string path = Normalize(virtualPath);
            if (overwrite)
            {
                await editing.ReplaceAsync(path, asset, id, editorMetadata, context.Cancellation).ConfigureAwait(true);
                return path;
            }
            byte[] bytes = serializer.Write(asset, id, editorMetadata);
            int slash = path.LastIndexOf('/');
            string folder = slash > 0 ? path[..slash] : "/";
            string fileName = path[(slash + 1)..];
            EnsureFolder(folder);
            if (!content.TryWriteAsset(folder, fileName, bytes, out string written))
            {
                throw new OperationException($"failed to write {path} (folder not writable?)");
            }
            if (!string.Equals(written, path, StringComparison.OrdinalIgnoreCase))
            {
                throw new OperationException($"wrote {written} instead of {path} (the name was sanitized or already taken)")
                    { Hint = "Use a name without spaces or special characters." };
            }
            return written;
        }

        private void EnsureFolder(string folder)
        {
            if (content.FolderExists(folder))
            {
                return;
            }
            int slash = folder.LastIndexOf('/');
            if (slash <= 0)
            {
                throw new OperationException($"content root not found: {folder}", OperationExitCode.InvalidArguments)
                    { Hint = "Paths start at a mounted root such as /Game." };
            }
            string parent = folder[..slash];
            EnsureFolder(parent);
            if (!content.TryCreateFolder(parent, folder[(slash + 1)..], out _))
            {
                throw new OperationException($"failed to create folder {folder}");
            }
        }

        public static JsonObject? ParseObject(string? text, string option)
        {
            if (string.IsNullOrWhiteSpace(text))
            {
                return null;
            }
            JsonNode? node;
            try
            {
                node = JsonNode.Parse(text);
            }
            catch (System.Text.Json.JsonException e)
            {
                throw new OperationException($"--{option} is not valid JSON: {e.Message}", OperationExitCode.InvalidArguments);
            }
            return node as JsonObject
                ?? throw new OperationException($"--{option} must be a JSON object", OperationExitCode.InvalidArguments);
        }

        public static OperationException Invalid(string what, IReadOnlyList<string> errors, OperationContext context)
        {
            foreach (string error in errors)
            {
                context.Error(error);
            }
            return new OperationException($"{what}: " + string.Join("; ", errors), OperationExitCode.InvalidArguments);
        }
    }

    internal sealed class MaterialCreateHandler(MaterialOperationFiles files)
        : IOperationHandler<MaterialCreateRequest, MaterialCreateResponse>
    {
        public async Task<MaterialCreateResponse> HandleAsync(MaterialCreateRequest request, OperationContext context)
        {
            string? text = request.Graph;
            if (request.GraphFile != null)
            {
                if (text != null)
                {
                    throw new OperationException("pass either --graph or --graph-file, not both", OperationExitCode.InvalidArguments);
                }
                if (!File.Exists(request.GraphFile))
                {
                    throw new OperationException($"graph file not found: {request.GraphFile}", OperationExitCode.InvalidArguments);
                }
                text = File.ReadAllText(request.GraphFile);
            }
            JsonObject spec = MaterialOperationFiles.ParseObject(text, "graph")
                ?? throw new OperationException("--graph (or --graph-file) is required", OperationExitCode.InvalidArguments);

            bool exists = files.Exists(request.Path);
            if (exists && !request.Replace)
            {
                throw new OperationException($"{request.Path} already exists", OperationExitCode.InvalidArguments)
                    { Hint = "Pass --replace to overwrite it (the asset id is kept)." };
            }

            MaterialGraph? graph = MaterialGraphSpec.Build(spec, files.Resolve, out IReadOnlyList<string> errors);
            if (graph == null)
            {
                throw MaterialOperationFiles.Invalid("invalid graph", errors, context);
            }
            // 型の組み立てまで通す(cook と同じコンパイラ)。構造だけの検証では Float3 × Float4 のような型の誤りが保存され、
            // そのマテリアルを使うレベルの cook で初めて失敗していた(Docs/Design/UeSceneComparison_Findings.md F-016)。
            SlangCompileResult compiled = new SlangMaterialCompiler().Compile(graph);
            if (compiled.HasErrors)
            {
                List<string> compileErrors = compiled.Diagnostics
                    .Where(d => d.Severity == DiagnosticSeverity.Error)
                    .Select(d => d.Node == null ? d.Message : $"{d.Node.Title}: {d.Message}")
                    .ToList();
                throw MaterialOperationFiles.Invalid("graph does not compile", compileErrors, context);
            }

            AssetId id = AssetId.New();
            string? metadata = null;
            if (exists)
            {
                (MaterialAsset _, string _, AssetFileHeader header) = files.Read<MaterialAsset>(request.Path);
                id = header.AssetId;
                metadata = header.EditorMetadata;
            }
            List<string> parameters = graph.Nodes.OfType<IParameterNode>()
                .Select(p => $"{p.ParameterKind}:{p.ParameterName}").Distinct().ToList();
            string path = MaterialOperationFiles.Normalize(request.Path);
            if (!request.DryRun)
            {
                var asset = new MaterialAsset { Graph = MaterialGraphDocument.FromGraph(graph) };
                path = await files.WriteAsync(request.Path, asset, id, metadata, overwrite: exists, context).ConfigureAwait(true);
            }
            return new MaterialCreateResponse(
                path, id.ToString(), exists, graph.Nodes.Count - 1, graph.Connections.Count, parameters, request.DryRun);
        }
    }

    internal sealed class MaterialInstanceHandler(MaterialOperationFiles files)
        : IOperationHandler<MaterialInstanceRequest, MaterialInstanceResponse>
    {
        public async Task<MaterialInstanceResponse> HandleAsync(MaterialInstanceRequest request, OperationContext context)
        {
            bool exists = files.Exists(request.Path);
            MaterialInstanceAsset instance;
            AssetId id;
            string? metadata = null;
            if (exists)
            {
                (instance, _, AssetFileHeader header) = files.Read<MaterialInstanceAsset>(request.Path);
                id = header.AssetId;
                metadata = header.EditorMetadata;
            }
            else
            {
                if (request.Parent == null)
                {
                    throw new OperationException($"{request.Path} does not exist; --parent is required to create it", OperationExitCode.InvalidArguments);
                }
                instance = new MaterialInstanceAsset();
                id = AssetId.New();
            }

            if (request.Parent != null)
            {
                if (!files.TryFind(request.Parent, out AssetRecord parent) || !files.IsMaterialLike(parent))
                {
                    throw new OperationException($"parent not found or not a material / material instance: {request.Parent}", OperationExitCode.InvalidArguments);
                }
                instance.Parent = parent.AssetId;
            }

            if (!MaterialInstanceChain.TryResolve(instance, id, files.Load, out MaterialAsset? root, out _, out string? chainError) || root == null)
            {
                throw new OperationException($"cannot resolve the parent chain: {chainError}", OperationExitCode.InvalidArguments);
            }

            IReadOnlyList<MaterialInstanceOverrideSpec.Change>? changes = MaterialInstanceOverrideSpec.Apply(
                instance, root.ToGraph(),
                MaterialOperationFiles.ParseObject(request.Textures, "textures"),
                MaterialOperationFiles.ParseObject(request.Scalars, "scalars"),
                MaterialOperationFiles.ParseObject(request.Vectors, "vectors"),
                files.Resolve, out IReadOnlyList<string> errors);
            if (changes == null)
            {
                throw MaterialOperationFiles.Invalid("invalid overrides", errors, context);
            }

            string path = MaterialOperationFiles.Normalize(request.Path);
            if (!request.DryRun)
            {
                path = await files.WriteAsync(request.Path, instance, id, metadata, overwrite: exists, context).ConfigureAwait(true);
            }
            var dtos = changes.Select(c => new MaterialOverrideChangeDto(c.Kind, c.Name, Describe(c.Before), Describe(c.After))).ToList();
            return new MaterialInstanceResponse(
                path, id.ToString(), !exists, files.PathOf(instance.Parent) ?? instance.Parent.ToString(), dtos, request.DryRun);
        }

        // texture override の値は AssetId の文字列 → 読みやすいよう仮想パスへ。
        private string? Describe(string? value) =>
            value != null && AssetId.TryParse(value, out AssetId id) ? files.PathOf(id) ?? value : value;
    }

    internal sealed class TextureSetHandler(MaterialOperationFiles files)
        : IOperationHandler<TextureSetRequest, TextureSetResponse>
    {
        public async Task<TextureSetResponse> HandleAsync(TextureSetRequest request, OperationContext context)
        {
            JsonObject values = MaterialOperationFiles.ParseObject(request.Values, "values")
                ?? throw new OperationException("--values is required", OperationExitCode.InvalidArguments);
            // dry-run は保存済みのファイルの写しで検査する(エディタの開いている実体を書き換えない)。
            AssetEdit<TextureAsset>? edit = request.DryRun
                ? null
                : await files.Editing.OpenAsync<TextureAsset>(request.Path, cancellation: context.Cancellation).ConfigureAwait(true);
            TextureAsset texture = edit?.Asset ?? files.Read<TextureAsset>(request.Path).Asset;

            var before = new Dictionary<string, string?>(StringComparer.Ordinal);
            foreach (KeyValuePair<string, JsonNode?> entry in values)
            {
                System.Reflection.PropertyInfo? property = texture.GetType().GetProperty(entry.Key,
                    System.Reflection.BindingFlags.Public | System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.IgnoreCase);
                if (property != null)
                {
                    before[property.Name] = property.GetValue(texture)?.ToString();
                }
            }
            var problems = new List<string>();
            JsonPropertyWriter.Apply(texture, request.Path, values, files.Resolve, problems);
            var after = before.Keys.ToDictionary(k => k, k => texture.GetType().GetProperty(k)!.GetValue(texture)?.ToString(), StringComparer.Ordinal);
            bool changed = after.Any(kv => kv.Value != before[kv.Key]);
            if (problems.Count > 0)
            {
                // 途中まで当たった値がエディタの開いている実体に残る = 未保存の変更として見えるようにしてから失敗を返す(黙って食い違わせない)。
                if (edit != null && changed)
                {
                    await edit.CommitAsync(new AssetCommit("Set Texture Settings (operation)") { Save = false }, context.Cancellation).ConfigureAwait(true);
                }
                throw MaterialOperationFiles.Invalid("invalid values", problems, context);
            }
            if (edit != null && changed)
            {
                await edit.CommitAsync(new AssetCommit("Set Texture Settings (operation)"), context.Cancellation).ConfigureAwait(true);
            }
            return new TextureSetResponse(MaterialOperationFiles.Normalize(request.Path), before, after, request.DryRun);
        }
    }

    internal sealed class MeshSetMaterialsHandler(MaterialOperationFiles files)
        : IOperationHandler<MeshSetMaterialsRequest, MeshSetMaterialsResponse>
    {
        public async Task<MeshSetMaterialsResponse> HandleAsync(MeshSetMaterialsRequest request, OperationContext context)
        {
            JsonObject? slots = MaterialOperationFiles.ParseObject(request.Slots, "slots");
            if (!request.List && slots == null)
            {
                throw new OperationException("--slots is required (or pass --list)", OperationExitCode.InvalidArguments);
            }
            // 一覧と dry-run は保存済みのファイルの写しで見る(エディタの開いている実体を書き換えない)。
            AssetEdit<StaticMeshAsset>? edit = request.List || request.DryRun
                ? null
                : await files.Editing.OpenAsync<StaticMeshAsset>(request.Mesh, cancellation: context.Cancellation).ConfigureAwait(true);
            StaticMeshAsset mesh = edit?.Asset ?? files.Read<StaticMeshAsset>(request.Mesh).Asset;

            var problems = new List<string>();
            var writes = new List<(int Index, AssetId Material)>();
            foreach (KeyValuePair<string, JsonNode?> entry in request.List ? new JsonObject() : slots!)
            {
                int index = mesh.Materials.FindIndex(s => string.Equals(s.ImportedName, entry.Key, StringComparison.OrdinalIgnoreCase));
                if (index < 0 && int.TryParse(entry.Key, out int parsed) && parsed >= 0 && parsed < mesh.Materials.Count)
                {
                    index = parsed;
                }
                if (index < 0)
                {
                    problems.Add($"slot '{entry.Key}' not found (slots: {string.Join(", ", mesh.Materials.Select((s, i) => $"[{i}] {s.ImportedName}"))})");
                    continue;
                }
                if (entry.Value == null)
                {
                    writes.Add((index, AssetId.Empty));
                    continue;
                }
                if (entry.Value is not JsonValue v || !v.TryGetValue(out string? path))
                {
                    problems.Add($"slot '{entry.Key}': expected a material virtual path or null");
                    continue;
                }
                // slot の静的型は MaterialAsset だが、インスタンスの cook 産物も同じ 'MATL' product
                // (MaterialInstanceAsset の注記)なので、ランタイムは区別せずに描く。
                if (!files.TryFind(path, out AssetRecord record) || !files.IsMaterialLike(record))
                {
                    problems.Add($"slot '{entry.Key}': not a material / material instance: {path}");
                    continue;
                }
                writes.Add((index, record.AssetId));
            }
            if (problems.Count > 0)
            {
                throw MaterialOperationFiles.Invalid("invalid slots", problems, context);
            }

            int changed = 0;
            foreach ((int index, AssetId material) in writes)
            {
                if (mesh.Materials[index].Material.Value != material)
                {
                    mesh.Materials[index].Material = new HardAssetId<MaterialAsset>(material);
                    changed++;
                }
            }
            if (changed > 0 && edit != null)
            {
                await edit.CommitAsync(new AssetCommit("Set Mesh Materials (operation)"), context.Cancellation).ConfigureAwait(true);
            }
            var dtos = mesh.Materials.Select((s, i) => new MeshMaterialSlotDto(
                i, s.ImportedName, s.Material.Value.IsValid ? files.PathOf(s.Material.Value) ?? s.Material.Value.ToString() : null)).ToList();
            return new MeshSetMaterialsResponse(MaterialOperationFiles.Normalize(request.Mesh), dtos, changed, request.DryRun);
        }
    }
}
