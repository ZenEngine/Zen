using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Mvvm;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.UI;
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
    /// (TransformComponent + StaticMeshComponent{_mesh, _overrideMaterials}。skinned ノードは
    /// SkinnedMeshComponent + AnimationComponent)をアクティブレベルへ生成する。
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
        private readonly IContentStore _content;
        private readonly ISceneAssetPipeline _pipeline; // マテリアル復元+メッシュ組み立て(共有)
        private readonly ILogService _log;
        private readonly IProgressService _progress; // FBX インポートの進捗(ステータスバー)
        private readonly IFileDialogService _dialogs;

        public ImportIntoLevelContribution(
            ICommandRegistry commands,
            IMenuService menus,
            ISceneService scene,
            ISelectionService selection,
            EntityFactory factory,
            IAssetImportService importService,
            IContentStore content,
            ISceneAssetPipeline pipeline,
            ILogService log,
            IProgressService progress,
            IFileDialogService dialogs,
            IImportOptionsPrompt? importPrompt = null)
        {
            _commands = commands;
            _menus = menus;
            _scene = scene;
            _selection = selection;
            _factory = factory;
            _importService = importService;
            _content = content;
            _pipeline = pipeline;
            _log = log;
            _progress = progress;
            _dialogs = dialogs;
            _importPrompt = importPrompt ?? HeadlessImportOptionsPrompt.Instance;
        }

        private readonly IImportOptionsPrompt _importPrompt; // インポート設定ダイアログ(未登録なら無対話)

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
            string? sourcePath = await _dialogs.PickOpenFileAsync("Import Into Level", new FileTypeFilter("Scene", "fbx", "gltf", "glb"));
            if (string.IsNullOrEmpty(sourcePath))
            {
                return;
            }

            // ---- 2) 取り込み先フォルダ(<コンテンツルート>/<FBX名>)を用意し、メッシュ + マニフェストをインポートする。 ----
            // 仮想ルートは "/" ではなく EditorPaths.ContentVirtualRoot("/Game")。"/" は索引に存在しない。
            string baseName = Path.GetFileNameWithoutExtension(sourcePath);
            string contentRoot = EditorPaths.ContentVirtualRoot;

            // インポート設定(前回の記録 → 既定)をダイアログで編集させる。
            object? options = _importService.CreateOptions(sourcePath);
            if (options != null
                && await _importPrompt.PromptAsync(new ImportPromptRequest
                {
                    SourcePath = sourcePath,
                    TargetFolderVirtual = contentRoot,
                    Options = options,
                }) == ImportPromptChoice.Cancel)
            {
                return;
            }

            string folderVirtual = contentRoot;
            if (options is not SceneImportOptions { CreateSubfolder: false })
            {
                folderVirtual = contentRoot + "/" + baseName;
                if (!_content.FolderExists(folderVirtual)
                    && !_content.TryCreateFolder(contentRoot, baseName, out folderVirtual))
                {
                    folderVirtual = contentRoot; // フォルダが作れない場合はコンテンツルート直下へ(致命ではない)
                }
            }

            _log.Log(LogLevel.Info, $"Import Into Level: {sourcePath} -> {folderVirtual}", category: "LogImport");

            // 進捗(ステータスバー)。FBX 展開は native ツール(数秒〜数十秒)なので不確定スピナー、
            // 以降のマテリアル/メッシュ組み立ては件数付き確定バーで出す。
            using IProgressHandle op = _progress.Begin($"Import {baseName}");
            op.Report($"FBX を展開中… ({baseName}.fbx)");
            using SceneImportOutcome? outcome = await _importService.ImportSceneAsync(folderVirtual, sourcePath, options);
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

            // ---- 3) テクスチャ解決 → マテリアル復元 → メッシュ組み立て(共有パイプライン)→ エンティティ生成。 ----
            SceneAssetComposeResult composed = await _pipeline.ComposeAsync(outcome, sourcePath, folderVirtual, op);
            op.Report("エンティティを生成中…");
            int entityCount = CreateEntities(
                manifest, baseName, composed.MeshIdsByGeometryFile, composed.MaterialIdsByName);
            _log.Log(LogLevel.Info,
                $"Import Into Level: meshes={composed.MeshIdsByGeometryFile.Count} " +
                $"materials={composed.MaterialIdsByName.Count} entities={entityCount}",
                category: "LogImport");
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

                // skinned ノードは SkinnedMeshComponent + AnimationComponent(既定クリップの入口。
                // クリップ未設定の間はバインドポーズ相当で描画される)。
                string meshTypeName = node.Skinned ? "SkinnedMeshComponent" : "StaticMeshComponent";
                ComponentInstance? transform = _factory.CreateComponent("TransformComponent");
                ComponentInstance? meshComponent = _factory.CreateComponent(meshTypeName);
                ComponentInstance? animation = node.Skinned ? _factory.CreateComponent("AnimationComponent") : null;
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
                    TypeLabel = meshTypeName,
                };
                // 当たり判定は明示の MeshCollider(Collision.md D4/§4-3。StaticMesh のみ)。
                ComponentInstance? collider = node.Skinned ? null : _factory.CreateComponent("MeshColliderComponent");
                transform.Id = doc.AllocateComponentId();
                meshComponent.Id = doc.AllocateComponentId();
                entity.AddComponent(transform);
                entity.AddComponent(meshComponent);
                if (collider is not null)
                {
                    collider.Id = doc.AllocateComponentId();
                    entity.AddComponent(collider);
                }
                if (animation is not null)
                {
                    animation.Id = doc.AllocateComponentId();
                    entity.AddComponent(animation);
                }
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
