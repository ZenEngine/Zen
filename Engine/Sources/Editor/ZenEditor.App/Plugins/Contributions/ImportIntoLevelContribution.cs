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
using ZenEditor.Mesh;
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
            SceneImportOutcome imported;
            try
            {
                imported = await _importService.ImportSceneAsync(folderVirtual, sourcePath, options);
            }
            catch (AssetImportException ex)
            {
                _log.Log(LogLevel.Error, $"Import Into Level: {ex.Message}", category: "LogImport");
                return;
            }
            using SceneImportOutcome outcome = imported;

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

            // 組み立ては取り込み操作(level.import-scene)と共有の純関数。作成リストは親 → 子の順で、
            // 1 エンティティ = 1 変更として適用する(SceneSync は Created 単位で Spawn + 全コンポーネント Attach を送る =
            // 子付きの部分木を 1 回で入れると子がランタイムへ届かない)。
            var warnings = new List<string>();
            List<ComposedEntity> composed = SceneLevelComposer.ComposeScene(
                manifest, rootName, meshIds, _factory, new DocumentIdSource(doc), strict: false, warnings);
            foreach (string warning in warnings)
            {
                _log.Log(LogLevel.Warning, $"Import Into Level: {warning}", category: "LogImport");
            }
            Entity? root = null;
            foreach (ComposedEntity item in composed)
            {
                int index = item.Parent == EntityId.None ? doc.Asset.Entities.Count : item.Index;
                doc.ApplyLocalChange(new CreateEntity(item.Entity, item.Parent, index));
                root ??= item.Entity;
            }
            if (root != null)
            {
                _selection.SetSelection(new object[] { root }, source: this);
            }
            return composed.Count - 1; // ルートを除いた子の数
        }

        /// <summary>開いているレベル文書の id 採番を作成リストへ渡す。</summary>
        private sealed class DocumentIdSource(EntityDocument document) : IEntityIdSource
        {
            public EntityId NextEntityId() => document.AllocateEntityId();

            public ComponentId NextComponentId() => document.AllocateComponentId();
        }
    }
}
