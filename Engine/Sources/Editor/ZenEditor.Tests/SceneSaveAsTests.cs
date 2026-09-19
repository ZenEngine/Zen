using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 名称未設定レベルの「名前を付けて保存」: 新 id で書き出し → document/セッションをその id に付け替え(再ロードなし)。
    /// </summary>
    public class SceneSaveAsTests
    {
        private sealed class FakeTools : IAssetTools
        {
            public Asset? Saved;
            public string? Folder;
            public string? BaseName;
            public bool Fail;

            public string? SaveAsNewAsset(Asset asset, string targetFolderVirtual, string baseName, string? editorMetadata, out AssetId newId)
            {
                if (Fail)
                {
                    newId = default;
                    return null;
                }
                Saved = asset;
                Folder = targetFolderVirtual;
                BaseName = baseName;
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

        private static (SceneService Svc, AssetSessionRegistry Sessions, FakeTools Tools) Make()
        {
            var mount = new ContentMount(new List<PathPair>());
            var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            var sessions = new AssetSessionRegistry();
            var assets = new AssetManager(new AssetSerializer(new AssetTypeRegistry()), db, mount, db, sessions);
            var tools = new FakeTools();
            return (new SceneService(assets, new UndoRedoHistory(), sessions, tools: tools), sessions, tools);
        }

        [Fact]
        public async Task SaveAs_AssignsNewId_RebindsSession_AndKeepsDocument()
        {
            (SceneService svc, AssetSessionRegistry sessions, FakeTools tools) = Make();
            svc.NewEmptyScene("Untitled");
            EntityDocument doc = svc.ActiveDocument!;
            Assert.False(svc.ActiveSceneId.IsValid);
            int changed = 0;
            svc.ActiveSceneChanged += () => changed++;

            string? path = await svc.SaveActiveSceneAsAsync("/Game/Levels", "MyLevel");

            Assert.Equal("/Game/Levels/MyLevel" + AssetFile.Extension, path);
            Assert.Same(doc.Asset, tools.Saved);
            Assert.True(svc.ActiveSceneId.IsValid);
            Assert.Equal((AssetId)svc.ActiveSceneId, doc.Asset.AssetId); // 実体が新 id を持つ
            Assert.Same(doc, svc.ActiveDocument);                        // 再ロードせず同じ document
            Assert.True(sessions.TryGet(svc.ActiveSceneId, out IAssetSession session));
            Assert.Same(doc.Session, session);                           // セッション登録も新 id に付け替わる
            Assert.False(sessions.TryGet(default, out _));
            Assert.Equal("MyLevel", svc.ActiveScene!.Name);
            Assert.False(doc.IsDirty);
            Assert.Equal(1, changed);

            // 既に id を持つレベルには効かない(通常保存へ)。
            Assert.Null(await svc.SaveActiveSceneAsAsync("/Game", "Other"));
        }

        [Fact]
        public async Task SaveAs_WriteFailure_LeavesSceneUntitled()
        {
            (SceneService svc, _, FakeTools tools) = Make();
            tools.Fail = true;
            svc.NewEmptyScene("Untitled");

            Assert.Null(await svc.SaveActiveSceneAsAsync("/Nope", "X"));
            Assert.False(svc.ActiveSceneId.IsValid);
            Assert.Null(await svc.SaveActiveSceneAsAsync("/Game", "")); // 空名は拒否
        }
    }
}
