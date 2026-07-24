using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Platform.Storage;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.Material;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// File &gt; Import Into Level…。FBX をシーンとしてインポートする:
    /// メッシュ群(ノード単位)を採用し、シーンマニフェスト(scene.json)からマテリアルを復元
    /// (テクスチャ解決 → MaterialAsset 生成)し、ノードごとに Entity
    /// (TransformComponent + StaticMeshComponent{_mesh, _overrideMaterials})をアクティブレベルへ生成する。
    /// 以降は既存機構がすべて面倒を見る: SceneSync が Spawn/Attach + RegisterAssetPath を送り、
    /// ランタイムは cook-on-resolve でマテリアル/テクスチャを解決して描画する。保存も通常の Save で載る。
    /// </summary>
    internal sealed class ImportIntoLevelContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly ISceneService _scene;
        private readonly ISelectionService _selection;
        private readonly EntityFactory _factory;
        private readonly IAssetImportService _importService;
        private readonly IAssetRegistry _registry;
        private readonly IContentStore _content;
        private readonly IAssetManager _manager;
        private readonly ISceneMeshComposer _meshComposer; // メッシュ最終アセットの組み立て役
        private readonly AssetSerializer _serializer; // 新規 MaterialAsset の書き出し(キャッシュ不関与)
        private readonly ILogService _log;
        private readonly IProgressService _progress; // FBX インポートの進捗(ステータスバー)

        public ImportIntoLevelContribution(
            ICommandRegistry commands,
            IMenuService menus,
            ISceneService scene,
            ISelectionService selection,
            EntityFactory factory,
            IAssetImportService importService,
            IAssetRegistry registry,
            IContentStore content,
            ISceneMeshComposer meshComposer,
            IAssetManager manager,
            AssetSerializer serializer,
            ILogService log,
            IProgressService progress)
        {
            _commands = commands;
            _menus = menus;
            _scene = scene;
            _selection = selection;
            _factory = factory;
            _importService = importService;
            _registry = registry;
            _content = content;
            _meshComposer = meshComposer;
            _manager = manager;
            _serializer = serializer;
            _log = log;
            _progress = progress;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "File.ImportIntoLevel",
                Title = "Import Into Level…",
                Category = "File",
                Execute = context => { _ = ImportIntoLevelAsync(); },
            });
            // "Import" セクションは既存の "Exit" セクションと自動セパレータで区切られる。
            _menus.Menu("MainMenu/File").Section("Import").Add("File.ImportIntoLevel");
        }

        private async Task ImportIntoLevelAsync()
        {
            try
            {
                await ImportIntoLevelCoreAsync();
            }
            catch (Exception ex)
            {
                // fire-and-forget(メニューコマンド)なので、ここで握り潰さず必ず痕跡を残す。
                _log.Log(LogLevel.Error, $"Import Into Level failed: {ex.Message}", category: "LogImport");
                System.Diagnostics.Debug.WriteLine($"[ImportIntoLevel] failed: {ex}");
            }
        }

        private async Task ImportIntoLevelCoreAsync()
        {
            // ---- 1) ソース FBX を選ぶ。 ----
            var lifetime = Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime;
            if (lifetime?.MainWindow is not { } window)
            {
                return;
            }
            IReadOnlyList<IStorageFile> files = await window.StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
            {
                Title = "Import Into Level",
                AllowMultiple = false,
                FileTypeFilter = new[] { new FilePickerFileType("FBX Scene") { Patterns = new[] { "*.fbx" } } },
            });
            string? sourcePath = files.Count > 0 ? files[0].TryGetLocalPath() : null;
            if (string.IsNullOrEmpty(sourcePath))
            {
                return;
            }

            // ---- 2) 取り込み先フォルダ(<コンテンツルート>/<FBX名>)を用意し、メッシュ + マニフェストをインポートする。 ----
            // 仮想ルートは "/" ではなく EditorPaths.ContentVirtualRoot("/Game")。"/" は索引に存在しない。
            string baseName = Path.GetFileNameWithoutExtension(sourcePath);
            string contentRoot = EditorPaths.ContentVirtualRoot;
            string folderVirtual = contentRoot + "/" + baseName;
            if (!_content.FolderExists(folderVirtual)
                && !_content.TryCreateFolder(contentRoot, baseName, out folderVirtual))
            {
                folderVirtual = contentRoot; // フォルダが作れない場合はコンテンツルート直下へ(致命ではない)
            }

            _log.Log(LogLevel.Info, $"Import Into Level: {sourcePath} -> {folderVirtual}", category: "LogImport");

            // 進捗(ステータスバー)。FBX 展開は native ツール(数秒〜数十秒)なので不確定スピナー、
            // 以降のマテリアル/メッシュ組み立ては件数付き確定バーで出す。
            using IProgressHandle op = _progress.Begin($"Import {baseName}");
            op.Report($"FBX を展開中… ({baseName}.fbx)");
            using SceneImportOutcome? outcome = await _importService.ImportSceneAsync(folderVirtual, sourcePath);
            if (outcome is null)
            {
                _log.Log(LogLevel.Error, $"Import Into Level: import failed for {sourcePath}(インポータ実行または採用に失敗)", category: "LogImport");
                return;
            }

            FbxSceneManifest? manifest = outcome.Manifest;
            if (manifest is null)
            {
                return; // マニフェスト無し = 組み立て不能(ImportSceneAsync 側で弾かれるが防御)
            }

            // ---- 3) テクスチャ解決 → マテリアル復元 → メッシュ組み立て → エンティティ生成。 ----
            // 順序が本質: slot 名 → MaterialAsset の対応を知ってからメッシュ(オーサリング型)を組む。
            Dictionary<string, AssetId> materialIds = await CreateMaterialsAsync(manifest, sourcePath, folderVirtual, op);
            Dictionary<string, AssetId> meshIds = ComposeMeshAssets(outcome, manifest, materialIds, folderVirtual, op);
            op.Report("エンティティを生成中…");
            int entityCount = CreateEntities(manifest, baseName, meshIds, materialIds);
            _log.Log(LogLevel.Info,
                $"Import Into Level: meshes={meshIds.Count} materials={materialIds.Count} entities={entityCount}",
                category: "LogImport");
        }

        /// <summary>
        /// メッシュ(オーサリング型)を組み立てる: geometry artifact + slot 名 → MaterialAsset 対応から
        /// StaticMeshAsset/SkinnedMeshAsset を構築し content へ書く(composer が GUID 採番・
        /// ImportMap は Visitor 機械生成)。戻り値 = geometry ファイル名 → AssetId(エンティティ生成キー)。
        /// 1 メッシュずつ読み・組み・解放する(シーン全体を byte[] で保持しない)。
        /// </summary>
        private Dictionary<string, AssetId> ComposeMeshAssets(
            SceneImportOutcome outcome, FbxSceneManifest manifest,
            Dictionary<string, AssetId> materialIds, string folderVirtual, IProgressHandle op)
        {
            var meshIds = new Dictionary<string, AssetId>(StringComparer.OrdinalIgnoreCase);
            int total = manifest.Nodes.Count;
            int index = 0;
            foreach (FbxSceneNode node in manifest.Nodes)
            {
                op.Report("メッシュを組み立て中…", ++index, total);
                if (node.Geometry == null || meshIds.ContainsKey(node.Geometry.File))
                {
                    continue;
                }
                if (!outcome.TryReadGeometry(node.Geometry, out byte[] geometry))
                {
                    _log.Log(LogLevel.Error,
                        $"Import Into Level: geometry artifact が読めません: {node.Geometry.File}(codec/version 不一致 or 破損)",
                        category: "LogImport");
                    continue;
                }

                var slots = new List<(string ImportedName, AssetId Material)>(node.Materials.Count);
                foreach (string materialName in node.Materials)
                {
                    slots.Add((materialName,
                        materialIds.TryGetValue(materialName, out AssetId materialId) ? materialId : default));
                }

                // skinned はスケルトン必須(採用済み .znasset を索引から引く)。
                AssetId skeleton = default;
                if (node.Skinned
                    && outcome.AdoptedAssets.TryGetValue(node.Skeleton, out string? skeletonVirtual)
                    && _registry.TryGetAsset(skeletonVirtual, out AssetRecord skeletonRecord))
                {
                    skeleton = skeletonRecord.AssetId;
                }

                AssetId? id = _meshComposer.ComposeInto(
                    folderVirtual, node.Name + ".znasset", node.Name, geometry, node.Skinned, skeleton, slots);
                if (id is { } meshId)
                {
                    meshIds[node.Geometry.File] = meshId;
                }
                else
                {
                    _log.Log(LogLevel.Error,
                        $"Import Into Level: メッシュ組み立てに失敗: {node.Name}", category: "LogImport");
                }
            }
            return meshIds;
        }

        // ===== マテリアル復元 =====

        /// <summary>マニフェストのマテリアル定義から MaterialAsset(.znasset)を生成する。名前 → AssetId を返す。</summary>
        private async Task<Dictionary<string, AssetId>> CreateMaterialsAsync(
            FbxSceneManifest manifest, string sourcePath, string folderVirtual, IProgressHandle op)
        {
            string sourceDir = Path.GetDirectoryName(sourcePath) ?? ".";
            uint textureTypeId = AssetTypeKey.Of(typeof(Texture2DAsset));

            // 既存テクスチャアセットの再利用表(ファイル名ステム → AssetId)。再インポートの重複を避ける。
            var textureByStem = new Dictionary<string, AssetId>(StringComparer.OrdinalIgnoreCase);
            foreach (AssetRecord record in _registry.Enumerate())
            {
                if (record.TypeId == textureTypeId)
                {
                    textureByStem.TryAdd(Path.GetFileNameWithoutExtension(record.Path), record.AssetId);
                }
            }

            var materialIds = new Dictionary<string, AssetId>(StringComparer.Ordinal);
            int total = manifest.Materials.Count;
            int index = 0;
            foreach (FbxSceneMaterial material in manifest.Materials)
            {
                op.Report("マテリアルを復元中…(テクスチャ取り込み)", ++index, total);
                if (string.IsNullOrEmpty(material.Name) || materialIds.ContainsKey(material.Name))
                {
                    continue;
                }

                // 役割ごとに圧縮を指定する(sRGB は Compression から導出=BaseColor のみ sRGB)。
                // 色=BC1/BC3、法線=BC5、ラフネス/メタリック=パックマスク(PackedMask)。
                AssetId albedoId = await ResolveTextureAsync(
                    sourceDir, folderVirtual, textureByStem, material.AlbedoTexture, material.AlbedoTextureRelative,
                    compression: TextureCompression.BaseColor);
                AssetId normalId = await ResolveTextureAsync(
                    sourceDir, folderVirtual, textureByStem, material.NormalTexture, material.NormalTextureRelative,
                    compression: TextureCompression.NormalMap);
                AssetId roughnessId = await ResolveTextureAsync(
                    sourceDir, folderVirtual, textureByStem, material.RoughnessTexture, material.RoughnessTextureRelative,
                    compression: TextureCompression.PackedMask);
                AssetId metallicId = await ResolveTextureAsync(
                    sourceDir, folderVirtual, textureByStem, material.MetallicTexture, material.MetallicTextureRelative,
                    compression: TextureCompression.PackedMask);

                // グラフ構築: Albedo テクスチャがあれば TextureSample.RGB → BaseColor、
                // 無ければ Vector3(baseColor 係数)→ BaseColor。Roughness/Metallic もテクスチャがあれば
                // TextureSample.R(単一チャネル・linear)→ ピンへ接続、無ければピン既定値へフォールバック。
                var graph = new MaterialGraph();
                graph.Output.Roughness.DefaultValue = material.Roughness;
                graph.Output.Metallic.DefaultValue = material.Metallic;
                if (albedoId.IsValid)
                {
                    var sample = new TextureSampleNode
                    {
                        Texture = new AssetId<Texture2DAsset>(albedoId),
                        ParameterName = "Albedo",
                        EditorX = 160,
                        EditorY = 160,
                    };
                    graph.Add(sample);
                    graph.Connect(sample.Outputs.First(p => p.Name == "RGB"), graph.Output.BaseColor);
                }
                else
                {
                    float[] color = material.BaseColor;
                    var constant = new Vector3Node
                    {
                        X = color.Length > 0 ? color[0] : 0.8f,
                        Y = color.Length > 1 ? color[1] : 0.8f,
                        Z = color.Length > 2 ? color[2] : 0.8f,
                        EditorX = 160,
                        EditorY = 160,
                    };
                    graph.Add(constant);
                    graph.Connect(constant.Outputs[0], graph.Output.BaseColor);
                }
                // ノーマルマップ: Output.Normal へ接続(生成コードが微分 TBN でワールドへ変換する)。
                if (normalId.IsValid)
                {
                    var normalSample = new TextureSampleNode
                    {
                        Texture = new AssetId<Texture2DAsset>(normalId),
                        ParameterName = "Normal",
                        EditorX = 160,
                        EditorY = 360,
                    };
                    graph.Add(normalSample);
                    graph.Connect(normalSample.Outputs.First(p => p.Name == "RGB"), graph.Output.Normal);
                }
                // ラフネス/メタリック: スカラ(linear)なので単一チャネル R を対応ピンへ接続する。
                // (テクスチャは linear データ。ランタイムは Unorm でサンプルするので色空間変換は不要。)
                if (roughnessId.IsValid)
                {
                    var roughnessSample = new TextureSampleNode
                    {
                        Texture = new AssetId<Texture2DAsset>(roughnessId),
                        ParameterName = "Roughness",
                        EditorX = 160,
                        EditorY = 560,
                    };
                    graph.Add(roughnessSample);
                    graph.Connect(roughnessSample.Outputs.First(p => p.Name == "R"), graph.Output.Roughness);
                }
                if (metallicId.IsValid)
                {
                    var metallicSample = new TextureSampleNode
                    {
                        Texture = new AssetId<Texture2DAsset>(metallicId),
                        ParameterName = "Metallic",
                        EditorX = 160,
                        EditorY = 760,
                    };
                    graph.Add(metallicSample);
                    graph.Connect(metallicSample.Outputs.First(p => p.Name == "R"), graph.Output.Metallic);
                }

                var asset = new MaterialAsset
                {
                    Graph = MaterialGraphDocument.FromGraph(graph),
                };
                // AssetId は自前採番(索引の反映を待たずに参照へ使える)。cook はランタイム解決時に走る。
                AssetId id = AssetId.New();
                byte[] bytes = _serializer.Write(asset, id, editorMetadata: null);
                if (_content.TryWriteAsset(folderVirtual, "M_" + material.Name + AssetFile.Extension, bytes, out _))
                {
                    materialIds[material.Name] = id;
                }
            }
            return materialIds;
        }

        /// <summary>
        /// FBX が参照するテクスチャを AssetId へ解決する。既存アセット(ファイル名ステム一致)を優先し、
        /// 無ければ実ファイル(絶対 → FBX 相対 → FBX 隣のファイル名)を探してインポートする。
        /// </summary>
        private async Task<AssetId> ResolveTextureAsync(
            string sourceDir, string folderVirtual, Dictionary<string, AssetId> textureByStem,
            string absolute, string relative, TextureCompression compression)
        {
            string fileName = Path.GetFileName(!string.IsNullOrEmpty(relative) ? relative : absolute);
            if (string.IsNullOrEmpty(fileName))
            {
                return default; // テクスチャ参照なし
            }

            string stem = Path.GetFileNameWithoutExtension(fileName);
            if (textureByStem.TryGetValue(stem, out AssetId existing))
            {
                // 既存(共有 or 再インポート)テクスチャも役割どおりの圧縮へ矯正する。
                // 変更するとソース payload が変わり、cook-on-resolve が自動で焼き直す。
                await ApplyTextureRoleAsync(existing, compression);
                return existing;
            }

            // オーサリング時の絶対パスは大抵無効なので、FBX 起点の相対を優先的に探す。
            // 拡張子は参照どおり → .tga → .png の順で試す(FBX が .png を参照していても
            // 手元の実体が .tga(等)のことはよくある。インポータ対応形式に限る)。
            var candidates = new List<string>();
            void AddWithExtensionVariants(string path)
            {
                if (string.IsNullOrEmpty(path))
                {
                    return;
                }
                candidates.Add(path);
                candidates.Add(Path.ChangeExtension(path, ".tga"));
                candidates.Add(Path.ChangeExtension(path, ".png"));
            }
            AddWithExtensionVariants(string.IsNullOrEmpty(relative) ? string.Empty : Path.Combine(sourceDir, relative));
            AddWithExtensionVariants(Path.Combine(sourceDir, fileName));
            AddWithExtensionVariants(absolute);
            string? found = candidates.FirstOrDefault(c => !string.IsNullOrEmpty(c) && File.Exists(c));
            if (found is null)
            {
                // 実体無し。FBX と同じフォルダに画像(.tga/.png)を置けば拾える(参照と拡張子が違ってもよい)。
                _log.Log(LogLevel.Warning,
                    $"Import Into Level: texture not found: {fileName}(FBXフォルダ {sourceDir} に実体がありません。マテリアルは baseColor へフォールバック)",
                    category: "LogImport");
                return default;
            }

            string? virtualPath = await _importService.ImportIntoAsync(folderVirtual, found);
            if (virtualPath is null || !_registry.TryGetAsset(virtualPath, out AssetRecord record))
            {
                _log.Log(LogLevel.Warning,
                    $"Import Into Level: texture import failed: {found}", category: "LogImport");
                return default;
            }
            textureByStem[stem] = record.AssetId;
            await ApplyTextureRoleAsync(record.AssetId, compression);
            return record.AssetId;
        }

        /// <summary>
        /// テクスチャアセットの Compression を役割どおりに矯正する(色=BaseColor / 法線=NormalMap /
        /// ラフネス・メタリック=PackedMask)。sRGB は cook 時に Compression から導出される(BaseColor のみ sRGB)。
        /// アセット既定は Compression=BaseColor。変更時はソース payload が変わり、cook-on-resolve
        /// (ソースハッシュ判定)が自動で再 cook する(texcook が payload の Compression を読んでフォーマット/sRGB を決める)。
        /// </summary>
        private async Task ApplyTextureRoleAsync(AssetId id, TextureCompression compression)
        {
            if (compression == TextureCompression.BaseColor)
            {
                return; // アセット既定のまま(Compression=BaseColor)
            }
            AssetHandle<Texture2DAsset> handle = await _manager.LoadAssetAsync(new AssetId<Texture2DAsset>(id));
            if (!handle.Id.IsValid || !_manager.TryGet(handle, out Texture2DAsset tex))
            {
                return;
            }
            if (tex.Compression != compression)
            {
                tex.Compression = compression;
                await _manager.SaveAsync(tex);
            }
        }

        // ===== エンティティ生成 =====

        private int CreateEntities(FbxSceneManifest manifest, string rootName,
            Dictionary<string, AssetId> meshIds, Dictionary<string, AssetId> materialIds)
        {
            if (_scene.ActiveDocument is null)
            {
                _scene.NewEmptyScene(rootName);
            }
            EntityDocument doc = _scene.ActiveDocument!;

            // ルート(グループ)エンティティ。ノードは全部この子(FBX の global transform を使うので階層は平坦で等価)。
            var root = new Entity
            {
                Id = doc.AllocateEntityId(),
                Name = rootName,
                TypeLabel = "TransformComponent",
            };
            if (_factory.CreateComponent("TransformComponent") is { } rootTransform)
            {
                rootTransform.Id = doc.AllocateComponentId();
                root.AddComponent(rootTransform);
            }
            doc.ApplyLocalChange(new CreateEntity(root, EntityId.None, doc.Asset.Entities.Count));

            int childIndex = 0;
            foreach (FbxSceneNode node in manifest.Nodes)
            {
                if (node.Geometry == null || !meshIds.TryGetValue(node.Geometry.File, out AssetId meshId))
                {
                    continue;
                }

                ComponentInstance? transform = _factory.CreateComponent("TransformComponent");
                ComponentInstance? meshComponent = _factory.CreateComponent("StaticMeshComponent");
                if (transform is null || meshComponent is null)
                {
                    continue; // スキーマ未整備(SchemaDump 未生成)の場合は何もできない
                }

                transform.Values.Fields["_translation"] = Vec3(node.Translation, 0f);
                transform.Values.Fields["_rotation"] = Quat(node.Rotation);
                transform.Values.Fields["_scale"] = Vec3(node.Scale, 1f);

                // マテリアルは entity へ焼かない: slot 対応はメッシュヘッダ(RegistryMeta.MaterialSlots)が
                // 真実で、ランタイムはメッシュ既定として自動で貼る。_overrideMaterials は「この entity だけ
                // 別マテリアル」の差分専用に空けておく(レベル→マテリアルの直接参照も作らない)。
                meshComponent.Values.Fields["_mesh"] = new ScalarValue(meshId.ToString());

                var entity = new Entity
                {
                    Id = doc.AllocateEntityId(),
                    Name = node.Name,
                    TypeLabel = "StaticMeshComponent",
                };
                transform.Id = doc.AllocateComponentId();
                meshComponent.Id = doc.AllocateComponentId();
                entity.AddComponent(transform);
                entity.AddComponent(meshComponent);
                entity.ActiveComponent = meshComponent;

                // 1 エンティティ = 1 変更(SceneSync は Created 単位で Spawn + 全コンポーネント Attach を送る)。
                doc.ApplyLocalChange(new CreateEntity(entity, root.Id, childIndex++));
            }

            // ---- FBX ライト → PointLight/DirectionalLightComponent。スポットは現状 point 扱い。 ----
            foreach (FbxSceneLight light in manifest.Lights)
            {
                string lightTypeName = light.Type switch
                {
                    1 => "DirectionalLightComponent",
                    2 => "SpotLightComponent",
                    _ => "PointLightComponent",
                };

                ComponentInstance? transform = _factory.CreateComponent("TransformComponent");
                ComponentInstance? lightComponent = _factory.CreateComponent(lightTypeName);
                if (transform is null || lightComponent is null)
                {
                    continue; // スキーマ未整備なら光源はスキップ(メッシュのみ取り込む)
                }

                transform.Values.Fields["_translation"] = Vec3(light.Translation, 0f);
                transform.Values.Fields["_rotation"] = Quat(light.Rotation);
                transform.Values.Fields["_scale"] = Vec3(Array.Empty<float>(), 1f);

                lightComponent.Values.Fields["_color"] = Color(light.Color);
                // FBX の Intensity(多くは 0〜100 規模)をエンジン値へ緩くマッピング(視認できる範囲へクランプ。編集で微調整可)。
                lightComponent.Values.Fields["_intensity"] = new ScalarValue(Math.Clamp(light.Intensity * 0.02f, 0.5f, 10f));
                if (light.Type != 1) // point / spot は減衰半径を持つ
                {
                    lightComponent.Values.Fields["_attenuationRadius"] =
                        new ScalarValue(light.Radius > 0.01f ? light.Radius : 8f);
                }
                if (light.Type == 2) // spot: コーン角(FBX は全角。エンジンは軸からの半角なので 1/2)
                {
                    float inner = light.InnerAngle > 0.01f ? light.InnerAngle * 0.5f : 15f;
                    float outer = light.OuterAngle > 0.01f ? light.OuterAngle * 0.5f : 25f;
                    if (outer <= inner)
                    {
                        outer = inner + 5f;
                    }
                    lightComponent.Values.Fields["_innerConeAngle"] = new ScalarValue(inner);
                    lightComponent.Values.Fields["_outerConeAngle"] = new ScalarValue(outer);
                }

                var lightEntity = new Entity
                {
                    Id = doc.AllocateEntityId(),
                    Name = string.IsNullOrEmpty(light.Name) ? lightTypeName : light.Name,
                    TypeLabel = lightTypeName,
                };
                transform.Id = doc.AllocateComponentId();
                lightComponent.Id = doc.AllocateComponentId();
                lightEntity.AddComponent(transform);
                lightEntity.AddComponent(lightComponent);
                lightEntity.ActiveComponent = lightComponent;
                doc.ApplyLocalChange(new CreateEntity(lightEntity, root.Id, childIndex++));
            }

            _selection.SetSelection(new object[] { root }, source: this);
            return childIndex;
        }

        private static StructValue Vec3(IReadOnlyList<float> values, float fallback)
        {
            var result = new StructValue();
            result.Fields["_x"] = new ScalarValue(values.Count > 0 ? values[0] : fallback);
            result.Fields["_y"] = new ScalarValue(values.Count > 1 ? values[1] : fallback);
            result.Fields["_z"] = new ScalarValue(values.Count > 2 ? values[2] : fallback);
            return result;
        }

        private static StructValue Color(IReadOnlyList<float> rgb)
        {
            var result = new StructValue();
            result.Fields["_r"] = new ScalarValue(rgb.Count > 0 ? rgb[0] : 1f);
            result.Fields["_g"] = new ScalarValue(rgb.Count > 1 ? rgb[1] : 1f);
            result.Fields["_b"] = new ScalarValue(rgb.Count > 2 ? rgb[2] : 1f);
            result.Fields["_a"] = new ScalarValue(1f);
            return result;
        }

        private static StructValue Quat(IReadOnlyList<float> values)
        {
            var result = new StructValue();
            result.Fields["_x"] = new ScalarValue(values.Count > 0 ? values[0] : 0f);
            result.Fields["_y"] = new ScalarValue(values.Count > 1 ? values[1] : 0f);
            result.Fields["_z"] = new ScalarValue(values.Count > 2 ? values[2] : 0f);
            result.Fields["_w"] = new ScalarValue(values.Count > 3 ? values[3] : 1f);
            return result;
        }
    }
}
