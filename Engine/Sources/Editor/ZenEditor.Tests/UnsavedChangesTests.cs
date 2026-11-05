using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 終了・再起動の前に聞く「未保存の変更」の集め方。Save All と同じ集合(レベルは document が dirty の真実、
    /// それ以外は AssetManager)を見る —— 片方だけ見ると「保存したのにまだ聞かれる」「聞かれずに消える」になる。
    /// </summary>
    public class UnsavedChangesTests
    {
        private static readonly AssetId LevelId = new(1, 0);
        private static readonly AssetId TextureId = new(2, 0);
        private static readonly AssetId MaterialId = new(3, 0);

        [Fact]
        public void NothingDirty_MeansNothingToAsk()
        {
            var scene = new FakeScene();
            Assert.Empty(UnsavedChanges.Collect(scene, new FakeAssets()));
            Assert.Equal(string.Empty, UnsavedChanges.Describe(Array.Empty<UnsavedItem>()));
        }

        [Fact]
        public void DirtyLevelIsListed_EvenThoughTheAssetManagerDoesNotKnowIt()
        {
            // レベルの dirty は編集セッションが持つ。AssetManager は保存済みレベルの id しか知らないので、
            // ここを別に見ないと「レベルの変更だけ黙って消える」。
            var scene = new FakeScene { Document = NewDirtyDocument(), SceneId = LevelId };
            var assets = new FakeAssets();

            UnsavedItem item = Assert.Single(UnsavedChanges.Collect(scene, assets, IdName));

            Assert.True(item.IsLevel);
            Assert.Equal(LevelId, item.Id);
            Assert.Equal("Level-1", item.DisplayName);
        }

        [Fact]
        public void UnnamedLevel_IsListedAsUntitled_WithAnInvalidId()
        {
            // まだファイルを持たないレベル(保存時に名前を聞く側)。
            var scene = new FakeScene { Document = NewDirtyDocument(), SceneId = default };

            UnsavedItem item = Assert.Single(UnsavedChanges.Collect(scene, new FakeAssets(), IdName));

            Assert.True(item.IsLevel);
            Assert.False(item.Id.IsValid);
            Assert.Equal("Untitled", item.DisplayName);
        }

        [Fact]
        public void DirtyAssetsAreListed_AndTheLevelIsNotCountedTwice()
        {
            // 保存済みレベルは AssetManager からも dirty で返り得る(Save All と同じ重複排除)。
            var scene = new FakeScene { Document = NewDirtyDocument(), SceneId = LevelId };
            var assets = new FakeAssets(LevelId, TextureId, MaterialId);

            IReadOnlyList<UnsavedItem> items = UnsavedChanges.Collect(scene, assets, IdName);

            Assert.Equal(3, items.Count);
            Assert.Single(items, i => i.Id == LevelId);
            Assert.Equal(new[] { "Level-1", "Asset-2", "Asset-3" }, items.Select(i => i.DisplayName));
            Assert.Equal(new[] { true, false, false }, items.Select(i => i.IsLevel));
        }

        [Fact]
        public void UnresolvableNames_FallBackToTheId_RatherThanBeingHidden()
        {
            // 名前が引けない(索引未反映)というだけで一覧から落とすと、その分が黙って捨てられる。
            var scene = new FakeScene();
            IReadOnlyList<UnsavedItem> items = UnsavedChanges.Collect(scene, new FakeAssets(TextureId));

            UnsavedItem item = Assert.Single(items);
            Assert.Equal(TextureId, item.Id);
            Assert.False(string.IsNullOrWhiteSpace(item.DisplayName));
        }

        [Fact]
        public void Describe_ListsItems_AndFoldsTheTailIntoACount()
        {
            UnsavedItem[] items = Enumerable.Range(1, 12)
                .Select(i => new UnsavedItem(new AssetId((ulong)i, 0), "A" + i, IsLevel: false))
                .ToArray();

            string text = UnsavedChanges.Describe(items, maxLines: 10);

            Assert.Contains("・A1", text);
            Assert.Contains("・A10", text);
            Assert.DoesNotContain("・A11", text);
            Assert.Contains("ほか 2 件", text);

            // 収まるなら件数行は出さない。
            Assert.DoesNotContain("ほか", UnsavedChanges.Describe(items.Take(3).ToArray(), maxLines: 10));
        }

        private static string? IdName(AssetId id) =>
            id == LevelId ? "Level-1" : id == TextureId ? "Asset-2" : id == MaterialId ? "Asset-3" : null;

        private static EntityDocument NewDirtyDocument()
        {
            var document = new EntityDocument(new LevelAsset { Name = "L" }, new UndoRedoHistory());
            document.ApplyLocalChange(new CreateEntity(document.AllocateEntityId(), EntityId.None, 0, "E"));
            Assert.True(document.IsDirty);
            return document;
        }

        private sealed class FakeScene : ISceneService
        {
            public EntityDocument? Document { get; set; }
            public AssetId SceneId { get; set; }

            public LevelAsset? ActiveScene => Document?.Asset as LevelAsset;
            public EntityDocument? ActiveDocument => Document;
            public AssetId ActiveSceneId => SceneId;
            public Task<bool> OpenSceneAsync(AssetId scene, CancellationToken cancellationToken = default)
                => Task.FromResult(false);
            public System.Threading.Tasks.Task<ZenEditor.Core.Assets.EntityDocument?> PrepareSceneAsync(AssetId scene, System.Threading.CancellationToken cancellationToken = default) => throw new System.NotSupportedException();
            public void ActivateScene(ZenEditor.Core.Assets.EntityDocument document, AssetId scene) => throw new System.NotSupportedException();
            public event Action? ActiveSceneChanged { add { } remove { } }
            public event Action? SceneContentChanged { add { } remove { } }
            public event Action<SceneChangeBatch>? Edited { add { } remove { } }
            public void NewEmptyScene(string name) { }
            public Task<string?> SaveActiveSceneAsAsync(string targetFolderVirtual, string baseName)
                => Task.FromResult<string?>(null);
            public void NotifyContentChanged() { }
        }

        private sealed class FakeAssets : IAssetManager
        {
            private readonly AssetId[] _dirty;

            public FakeAssets(params AssetId[] dirty) => _dirty = dirty;

            public bool IsDirty(AssetId id) => Array.IndexOf(_dirty, id) >= 0;
            public IReadOnlyCollection<AssetId> DirtyAssets => _dirty;
            public void MarkDirty(AssetId id) { }
            public void ClearDirty(AssetId id) { }
            public event Action<AssetDirtyChanged>? DirtyChanged { add { } remove { } }
            public event Action<AssetId>? Saved { add { } remove { } }
            public Task<AssetHandle<T>> LoadAssetAsync<T>(AssetId id, CancellationToken cancellationToken = default)
                where T : Asset => Task.FromResult(default(AssetHandle<T>));
            public Task SaveAsync(Asset assetToSave) => Task.CompletedTask;
            public void NotifyExternalOverwrite(AssetId id, Asset? reloaded = null) { }
            public void Replace(AssetId id, Asset asset, string? editorMetadata) => throw new System.NotSupportedException();
            public AssetHandle<T> Register<T>(AssetId id, T asset) where T : Asset => new(id);
            public bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : Asset { asset = null!; return false; }
            public T Get<T>(AssetHandle<T> handle) where T : Asset => throw new KeyNotFoundException();
            public bool TryGetUntyped(AssetHandle handle, out Asset asset) { asset = null!; return false; }
        }
    }
}
