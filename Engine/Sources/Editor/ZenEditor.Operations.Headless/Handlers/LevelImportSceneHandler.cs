using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Mesh;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>level.import-scene</c> の headless 実装(Docs/Design/GltfFeatureTests.md §4)。順序が契約:
    /// 既存判定 → 一時フォルダで取り込み・組み立て・保存 → 読み直して検証 → 検証が通ったときだけ差し替え。
    /// 途中で失敗しても既存のレベルと生成物は無傷。差し替え区間の失敗に備え、引き継ぐ AssetId を復旧記録
    /// (<see cref="LevelReplaceRecord"/>。対象レベルごと・一時フォルダとは独立)に何かを消す前に書き、次の実行がそれを優先して使う。
    /// </summary>
    internal sealed class LevelImportSceneHandler(
        IAssetImportService import, ISceneAssetPipeline pipeline, IContentStore content, IContentMount mount,
        IAssetRegistry registry, AssetSerializer serializer, EntityFactory factory)
        : IOperationHandler<LevelImportSceneRequest, LevelImportSceneResponse>
    {
        public async Task<LevelImportSceneResponse> HandleAsync(LevelImportSceneRequest request, OperationContext context)
        {
            string source = Path.GetFullPath(request.SourceFile);
            if (!File.Exists(source))
            {
                throw new OperationException($"Source file not found: {request.SourceFile}", OperationExitCode.InvalidArguments);
            }
            if (!(request.MetersPerUnit > 0.0))
            {
                throw new OperationException($"--meters-per-unit must be > 0 (got {request.MetersPerUnit})", OperationExitCode.InvalidArguments);
            }
            // 単位の上書きは cook の前の幾何に掛ける(後からルートを拡大すると、極小の幾何が cook の溶接・量子化で潰れたまま)。
            object? options = import.CreateOptions(source);
            if (request.MetersPerUnit != 1.0)
            {
                if (options is not GltfImportOptions gltfOptions)
                {
                    throw new OperationException("--meters-per-unit is supported for glTF sources only", OperationExitCode.InvalidArguments);
                }
                gltfOptions.MetersPerUnit = request.MetersPerUnit;
            }
            if (request.MeshNamesFromMesh)
            {
                if (options is not SceneImportOptions sceneOptions)
                {
                    throw new OperationException("--mesh-names-from-mesh is supported for scene sources only", OperationExitCode.InvalidArguments);
                }
                sceneOptions.MeshAssetNames = SceneMeshAssetNaming.MeshName;
            }
            string folder = request.Folder.TrimEnd('/');
            // 名前は ContentDatabase が保存時に正規化するのと同じ規則で先に決め、既存判定・作成・改名・保存で同じ名前を使う
            // (正規化で別名になると、旧生成物を消した後で保存先が食い違う)。検証はフォルダを作るより前(何も変えずに拒否)。
            string folderName = AssetNaming.Sanitize(Path.GetFileNameWithoutExtension(source), "Folder");
            string name = string.IsNullOrWhiteSpace(request.Name) ? AssetNaming.Sanitize("PL_" + folderName) : request.Name!;
            if (!string.Equals(AssetNaming.Sanitize(name), name, StringComparison.Ordinal))
            {
                throw new OperationException(
                    $"--name '{name}' contains characters not allowed in asset names (use '{AssetNaming.Sanitize(name)}')",
                    OperationExitCode.InvalidArguments);
            }
            EnsureFolder(folder);
            string levelFile = name + AssetFile.Extension;
            string levelPath = folder + "/" + levelFile;
            string assetFolder = folder + "/" + folderName;
            string stagingName = "_staging_" + folderName;
            string staging = folder + "/" + stagingName;
            // 復旧記録(引き継ぐ AssetId)。対象レベルごと・一時フォルダの寿命と独立に置き、差し替えが最後まで終わったときだけ消す。
            string recordPath = LevelReplaceRecord.PathFor(RealFolder(folder), name);

            // ---- 1) 既存の判定(まだ何も変えない)。 ----
            bool levelExists = TryResolveExisting(levelPath, out string existingLevelReal);
            bool assetFolderExists = content.FolderExists(assetFolder);
            if ((levelExists || assetFolderExists) && !request.Replace)
            {
                throw new OperationException(
                    $"Already exists: {(levelExists ? levelPath : assetFolder)} (use --replace to rebuild)", OperationExitCode.InvalidArguments);
            }
            AssetId keepId = ReadRecord(recordPath, levelPath); // 前回の差し替えが途中で失敗した = これが唯一の記録
            bool recordFromPreviousRun = keepId.IsValid;
            if (!keepId.IsValid && levelExists && AssetFile.TryReadHeader(existingLevelReal, out AssetFileHeader header))
            {
                keepId = header.AssetId;
            }
            if (content.FolderExists(staging) && !content.TryDeleteFolder(staging))
            {
                throw new OperationException($"Cannot delete the stale staging folder {staging}");
            }
            if (keepId.IsValid && !recordFromPreviousRun)
            {
                LevelReplaceRecord.Write(recordPath, levelPath, keepId); // 何かを消すより前に残す(前回の記録は書き直さない)
            }

            // ---- 2) 一時フォルダで取り込み・組み立て。 ----
            if (!content.TryCreateFolder(folder, stagingName, out string createdStaging)
                || !string.Equals(createdStaging, staging, StringComparison.OrdinalIgnoreCase))
            {
                throw new OperationException($"Cannot create the staging folder {staging}");
            }
            bool swapping = false; // 差し替え区間に入った(旧レベル・旧生成物を消し始めた)
            try
            {
                SceneImportOutcome imported;
                try
                {
                    imported = await import.ImportSceneAsync(staging, source, options);
                }
                catch (AssetImportException ex)
                {
                    throw new OperationException(ex.Message);
                }
                using SceneImportOutcome outcome = imported;
                FbxSceneManifest manifest = outcome.Manifest
                    ?? throw new OperationException($"Import failed for {source} (no scene manifest)");
                SceneAssetComposeResult composed = await pipeline.ComposeAsync(outcome, source, staging, progress: null);
                foreach (string gap in composed.KnownGaps)
                {
                    context.Warning("known gap: " + gap);
                }
                // manifest が求めるマテリアルが全部できていること(保存に失敗したマテリアルはメッシュのスロットが空になり、
                // 参照表にも載らないので閉包の検証では見えない)。
                string[] missingMaterials = manifest.Materials
                    .Where(m => !string.IsNullOrEmpty(m.Name) && !composed.MaterialIdsByName.ContainsKey(m.Name))
                    .Select(m => m.Name).ToArray();
                if (missingMaterials.Length > 0)
                {
                    throw new OperationException($"Materials were not created: {string.Join(", ", missingMaterials)}");
                }

                var ids = new SequentialEntityIdSource();
                var warnings = new List<string>();
                List<ComposedEntity> scene = SceneLevelComposer.ComposeScene(
                    manifest, folderName, composed.MeshIdsByGeometryFile, factory, ids, strict: true, warnings);
                List<ComposedEntity> environment = request.NoEnvironment
                    ? new List<ComposedEntity>()
                    : SceneLevelComposer.StandardEnvironment(factory, ids);
                int expectedMeshes = scene.Count(e => e.Entity.Components.Any(c => IsMeshComponent(c.Type.Name)));
                if (expectedMeshes == 0)
                {
                    throw new OperationException($"No mesh entity was composed from {source}");
                }

                var level = new LevelAsset { Name = name };
                level.BindSchema(factory.Registry); // 未 bind だと保存が Entities を Capture しない(EntityAsset)
                level.Entities.AddRange(SceneLevelComposer.BuildTree(environment.Concat(scene)));
                if (!content.TryWriteAsset(staging, levelFile, serializer.Write(level, AssetId.New(), editorMetadata: null), out string stagedLevel))
                {
                    throw new OperationException($"Cannot write the level into {staging}");
                }

                // ---- 3) 読み直して検証。 ----
                Verify(stagedLevel, expectedEntities: scene.Count + environment.Count, expectedMeshes,
                    expectEnvironment: !request.NoEnvironment);

                // ---- 4) 差し替え(検証の後だけ)。 ----
                swapping = true;
                if (levelExists && !content.TryDeleteAsset(levelPath))
                {
                    throw new OperationException($"Cannot delete the old level {levelPath}");
                }
                if (assetFolderExists && !content.TryDeleteFolder(assetFolder))
                {
                    throw new OperationException($"Cannot delete the old asset folder {assetFolder}");
                }
                if (!content.TryDeleteAsset(stagedLevel) || !content.TryRenameFolder(staging, folderName, out string renamed))
                {
                    throw new OperationException($"Cannot move {staging} to {assetFolder}");
                }
                AssetId finalId = keepId.IsValid ? keepId : AssetId.New();
                if (!content.TryWriteAsset(folder, levelFile, serializer.Write(level, finalId, editorMetadata: null), out string finalLevel)
                    || !string.Equals(finalLevel, levelPath, StringComparison.OrdinalIgnoreCase))
                {
                    throw new OperationException($"Cannot write the level {levelPath} (wrote {finalLevel})");
                }
                Verify(finalLevel, expectedEntities: scene.Count + environment.Count, expectedMeshes,
                    expectEnvironment: !request.NoEnvironment);
                LevelReplaceRecord.Delete(recordPath); // 差し替えが最後まで終わった

                return new LevelImportSceneResponse(levelPath, renamed, finalId.ToString(),
                    composed.MeshIdsByGeometryFile.Count, composed.MaterialIdsByName.Count, scene.Count + environment.Count,
                    composed.KnownGaps.ToList());
            }
            catch
            {
                // 差し替え前の失敗: 一時フォルダを消す(既存は無傷)。復旧記録は、前回の失敗から引き継いだものなら残し、
                // 今回書いたものは消す(既存レベルの id はレベル自身から読める)。差し替え区間の失敗: 復旧記録を残す
                // (次の実行が控えた id を引き継ぐ)。
                if (!swapping)
                {
                    if (content.FolderExists(staging))
                    {
                        content.TryDeleteFolder(staging);
                    }
                    if (!recordFromPreviousRun)
                    {
                        LevelReplaceRecord.Delete(recordPath);
                    }
                }
                throw;
            }
        }

        private static bool IsMeshComponent(string typeName) =>
            typeName is "StaticMeshComponent" or "SkinnedMeshComponent";

        /// <summary>保存したレベルを読み直し、エンティティ数・メッシュ参照の解決・環境の有無を確かめる。</summary>
        private void Verify(string levelVirtualPath, int expectedEntities, int expectedMeshes, bool expectEnvironment)
        {
            if (!TryResolveExisting(levelVirtualPath, out string real) || serializer.Read(real) is not LevelAsset reloaded)
            {
                throw new OperationException($"Verification failed: cannot read back {levelVirtualPath}");
            }
            LevelPersistence.Hydrate(reloaded, factory);
            var all = new List<Entity>();
            void Walk(IEnumerable<Entity> entities)
            {
                foreach (Entity entity in entities)
                {
                    all.Add(entity);
                    Walk(entity.Children);
                }
            }
            Walk(reloaded.Entities);
            if (all.Count != expectedEntities)
            {
                throw new OperationException($"Verification failed: {levelVirtualPath} has {all.Count} entities (expected {expectedEntities})");
            }
            int meshes = 0;
            foreach (ComponentInstance component in all.SelectMany(e => e.Components).Where(c => IsMeshComponent(c.Type.Name)))
            {
                string? text = component.Values.Fields.TryGetValue("_mesh", out PropertyValue? value)
                    ? (value as ScalarValue)?.Boxed?.ToString() : null;
                if (!AssetId.TryParse(text, out AssetId meshId) || !registry.TryGetAsset(meshId, out _))
                {
                    throw new OperationException($"Verification failed: {levelVirtualPath} has an unresolved mesh reference '{text}'");
                }
                ++meshes;
            }
            if (meshes != expectedMeshes)
            {
                throw new OperationException($"Verification failed: {levelVirtualPath} has {meshes} mesh components (expected {expectedMeshes})");
            }
            if (expectEnvironment
                && (!all.Any(e => e.Components.Any(c => c.Type.Name == "DirectionalLightComponent"))
                    || !all.Any(e => e.Components.Any(c => c.Type.Name == "SkyAtmosphereComponent"))))
            {
                throw new OperationException($"Verification failed: {levelVirtualPath} lacks the standard environment");
            }
            VerifyClosure(levelVirtualPath, real);
        }

        /// <summary>
        /// 参照の閉包(レベル → メッシュ → マテリアル → テクスチャ)を各ファイルの参照表(header の Imports)でたどり、
        /// 解決できない参照・読めないファイルがあれば失敗にする(消えたテクスチャを指すマテリアルなどを撮影の前に捕まえる)。
        /// </summary>
        private void VerifyClosure(string levelVirtualPath, string levelReal)
        {
            var visited = new HashSet<AssetId>();
            var pending = new Stack<(string Owner, string Real)>();
            pending.Push((levelVirtualPath, levelReal));
            while (pending.Count > 0)
            {
                (string owner, string ownerReal) = pending.Pop();
                if (!AssetFile.TryReadHeader(ownerReal, out AssetFileHeader header))
                {
                    throw new OperationException($"Verification failed: cannot read the header of {owner}");
                }
                foreach (AssetImport import in header.Imports)
                {
                    if (!visited.Add(import.Id))
                    {
                        continue;
                    }
                    if (!registry.TryGetAsset(import.Id, out AssetRecord record) || !TryResolveExisting(record.Path, out string importReal))
                    {
                        throw new OperationException($"Verification failed: {owner} references a missing asset {import.Id}");
                    }
                    pending.Push((record.Path, importReal));
                }
            }
        }

        private bool TryResolveExisting(string virtualPath, out string real)
        {
            return mount.TryResolve(virtualPath, out real) && !string.IsNullOrEmpty(real) && File.Exists(real);
        }

        /// <summary>仮想フォルダを親から順に作る(/Game は既存)。</summary>
        private void EnsureFolder(string folder)
        {
            if (content.FolderExists(folder))
            {
                return;
            }
            int slash = folder.LastIndexOf('/');
            if (slash <= 0)
            {
                throw new OperationException($"Folder not found: {folder}", OperationExitCode.InvalidArguments);
            }
            string parent = folder[..slash];
            EnsureFolder(parent);
            if (!content.TryCreateFolder(parent, folder[(slash + 1)..], out _))
            {
                throw new OperationException($"Cannot create folder {folder}");
            }
        }

        private string RealFolder(string virtualFolder) =>
            mount.TryResolve(virtualFolder, out string real) && !string.IsNullOrEmpty(real)
                ? real
                : throw new OperationException($"Cannot resolve folder {virtualFolder}");

        private static AssetId ReadRecord(string path, string levelPath)
        {
            try
            {
                return LevelReplaceRecord.Read(path, levelPath);
            }
            catch (InvalidDataException e)
            {
                throw new OperationException(e.Message);
            }
        }
    }
}
