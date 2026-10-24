using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    public class SceneUndoLifetimeTests
    {
        private static (SceneService Scene, AssetManager Assets, UndoRedoHistory Undo) Make()
        {
            var mount = new ContentMount(new List<PathPair>());
            var database = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            var sessions = new AssetSessionRegistry();
            var assets = new AssetManager(new AssetSerializer(new AssetTypeRegistry()), database, mount, database, sessions);
            var undo = new UndoRedoHistory();
            var scene = new SceneService(assets, undo, sessions, tools: new SaveTools());
            return (scene, assets, undo);
        }

        private static EntityId EditWithRedo(EntityDocument document, IUndoRedo undo)
        {
            EntityId entity = document.AllocateEntityId();
            document.ApplyLocalChange(new CreateEntity(entity, EntityId.None, 0, "Original"));
            document.ApplyLocalChange(new RenameEntity(entity, "Renamed"));
            undo.Undo();
            Assert.True(undo.CanUndo);
            Assert.True(undo.CanRedo);
            return entity;
        }

        [Fact]
        public void NewScene_DropsUndoAndRedoForPreviousDocument()
        {
            var (scene, _, undo) = Make();
            scene.NewEmptyScene("Scene A");
            EntityDocument previous = scene.ActiveDocument!;
            EntityId entity = EditWithRedo(previous, undo);

            scene.NewEmptyScene("Scene B");

            Assert.NotSame(previous, scene.ActiveDocument);
            Assert.Empty(undo.History);
            Assert.False(undo.CanUndo);
            Assert.False(undo.CanRedo);
            undo.Undo();
            undo.Redo();
            Assert.True(previous.Index.TryGetEntity(entity, out var original));
            Assert.Equal("Original", original.Name);
            Assert.Empty(scene.ActiveScene!.Entities);
        }

        [Fact]
        public async Task OpenScene_DropsPreviousHistoryBeforeAnnouncingNewDocument()
        {
            var (scene, assets, undo) = Make();
            scene.NewEmptyScene("Scene A");
            EntityDocument previous = scene.ActiveDocument!;
            EntityId entity = EditWithRedo(previous, undo);
            AssetId nextId = AssetId.New();
            assets.Register(nextId, new LevelAsset { Name = "Scene B" });
            bool announced = false;
            scene.ActiveSceneChanged += () =>
            {
                announced = true;
                Assert.Empty(undo.History);
                Assert.Equal("Scene B", scene.ActiveScene!.Name);
            };

            Assert.True(await scene.OpenSceneAsync(nextId));

            Assert.True(announced);
            Assert.False(undo.CanUndo);
            Assert.False(undo.CanRedo);
            undo.Undo();
            Assert.True(previous.Index.TryGetEntity(entity, out _));
            Assert.Empty(scene.ActiveScene!.Entities);
        }

        [Fact]
        public async Task FailedOpen_PreservesCurrentDocumentAndHistory()
        {
            var (scene, _, undo) = Make();
            scene.NewEmptyScene("Scene A");
            EntityDocument document = scene.ActiveDocument!;
            EntityId entity = EditWithRedo(document, undo);

            Assert.False(await scene.OpenSceneAsync(AssetId.New()));

            Assert.Same(document, scene.ActiveDocument);
            Assert.Equal(2, undo.History.Count);
            Assert.Equal(1, undo.AppliedCount);
            undo.Redo();
            Assert.True(document.Index.TryGetEntity(entity, out var renamed));
            Assert.Equal("Renamed", renamed.Name);
        }

        [Fact]
        public async Task SaveAs_PreservesUndoAndRedoForSameDocument()
        {
            var (scene, _, undo) = Make();
            scene.NewEmptyScene("Untitled");
            EntityDocument document = scene.ActiveDocument!;
            EntityId entity = EditWithRedo(document, undo);

            string? path = await scene.SaveActiveSceneAsAsync("/Game/Levels", "Saved");

            Assert.NotNull(path);
            Assert.Same(document, scene.ActiveDocument);
            Assert.True(scene.ActiveSceneId.IsValid);
            Assert.Equal(2, undo.History.Count);
            Assert.Equal(1, undo.AppliedCount);
            undo.Undo();
            Assert.False(document.Index.TryGetEntity(entity, out _));
            undo.Redo();
            undo.Redo();
            Assert.True(document.Index.TryGetEntity(entity, out var renamed));
            Assert.Equal("Renamed", renamed.Name);
        }

        private sealed class SaveTools : IAssetTools
        {
            public string? SaveAsNewAsset(Asset asset, string targetFolderVirtual, string baseName,
                string? editorMetadata, out AssetId newId)
            {
                newId = AssetId.New();
                return targetFolderVirtual + "/" + baseName + AssetFile.Extension;
            }

            public string? CreateAsset(SubclassOf<Asset> assetType, string targetFolderVirtual) => null;
            public string? CreateAsset(SubclassOf<Asset> assetType, string targetFolderVirtual, string? baseName, Action<Asset>? configure) => null;
            public string? CreateAsset(SubclassOf<Asset> assetType, string targetFolderVirtual, string? baseName, object? options, Action<Asset>? configure) => null;
            public string? CreateAsset<T>(string targetFolderVirtual) where T : Asset => null;
            public string? DuplicateAsset(string assetVirtualPath) => null;
            public string? CreateFolder(string parentVirtualPath, string folderName) => null;
            public bool DeleteAsset(string assetVirtualPath) => false;
            public bool DeleteFolder(string folderVirtualPath) => false;
            public string? RenameAsset(string assetVirtualPath, string newBaseName) => null;
            public string? RenameFolder(string folderVirtualPath, string newName) => null;
        }
    }
}
