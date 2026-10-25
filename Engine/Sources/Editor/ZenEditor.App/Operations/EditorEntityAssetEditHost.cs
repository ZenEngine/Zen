using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations;
using ZenEditor.Operations.Headless;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.App.Operations
{
    /// <summary>
    /// エディタのレベルの確定の窓口(<see cref="IEntityAssetEditHost"/>。Docs/Design/SceneEditModel.md §4)。
    /// そのレベルを開いていれば**開いている文書**へ当てる = GUI の編集と同じ Undo・dirty・ランタイム同期・表示の追従。
    /// 開いていなければ zen.exe と同じくファイルから組んだ文書へ当て、<see cref="IAssetEditHost.ReplaceAsync"/> で確定する
    /// (ファイルを書き、ロード済みの実体を差し替える。未保存の変更がある・編集タブが開いているなら拒否)。
    /// </summary>
    internal sealed class EditorEntityAssetEditHost(
        ISceneService scenes, IAssetManager assets, IContentMount mount, AssetSerializer serializer, IAssetEditHost assetHost,
        AssetEditLocks locks, ISelectionService selection, EntityFactory? factory = null) : IEntityAssetEditHost
    {
        public string Name => OperationHosts.Editor;

        public Task<EntityAssetEdit> OpenAsync(string levelPath, CancellationToken cancellation = default)
        {
            (string path, _, AssetFileHeader header) = EntityAssetFiles.Resolve(mount, levelPath);
            if (scenes.ActiveDocument is { } document && scenes.ActiveSceneId == header.AssetId)
            {
                // ユーザーの操作の途中(ギズモ・詳細パネルのドラッグ、ブラシのストローク)に割り込むと、op の変更がその操作の Undo 単位に
                // 取り込まれ、取り消し(Esc)で一緒に消える(応答は「保存済み」のまま)。操作が終わってから受け付ける(Operations.md §3.1)。
                if (locks.TryGetReason(header.AssetId, out string reason))
                {
                    throw new OperationException($"{levelPath} is being edited in the editor ({reason})")
                        { Hint = "Finish the stroke in the editor (release the mouse button) and retry." };
                }
                if (document.Undo.IsComposing)
                {
                    throw new OperationException($"{levelPath} is in the middle of an editor operation (a drag or an open edit)")
                        { Hint = "Finish the operation in the editor (release the mouse button) and retry." };
                }
                return Task.FromResult<EntityAssetEdit>(new OpenDocumentEdit(document, path, assets, selection));
            }
            return Task.FromResult<EntityAssetEdit>(new ReplaceEdit(EntityAssetFiles.Open(mount, serializer, factory, levelPath), assetHost));
        }

        public Task<EntityAssetView> ReadAsync(string levelPath, CancellationToken cancellation = default)
        {
            (string path, _, AssetFileHeader header) = EntityAssetFiles.Resolve(mount, levelPath);
            if (scenes.ActiveDocument is { } document && scenes.ActiveSceneId == header.AssetId)
            {
                // 開いている文書(未保存の編集・Prefab の派生個体を含む)。読むだけなので操作の途中でも拒否しない。
                return Task.FromResult(new EntityAssetView(document, path, IsOpenInEditor: true, HasUnloadedExtensions: false));
            }
            EntityAssetFiles.OpenedLevel opened = EntityAssetFiles.Open(mount, serializer, factory, levelPath);
            return Task.FromResult(new EntityAssetView(opened.Document, opened.VirtualPath, IsOpenInEditor: false, opened.HasExtensionData));
        }

        /// <summary>開いている文書。変更は既に文書の編集入口を通っている(Undo・dirty・同期)。確定 = 必要なら保存するだけ。</summary>
        private sealed class OpenDocumentEdit(EntityDocument document, string virtualPath, IAssetManager assets, ISelectionService selection)
            : EntityAssetEdit(document, virtualPath)
        {
            public override bool IsOpenInEditor => true;

            // GUI の削除と同じ入口: 消える個体を同じ Undo の中で、適用より先に選択から外す。
            public override void Apply(IReadOnlyList<ISceneChange> changes, string label) => EntityEdits.Apply(Document, changes, label, selection);

            public override async Task<bool> CommitAsync(bool save, CancellationToken cancellation = default)
            {
                if (!save)
                {
                    return false;
                }
                await assets.SaveAsync(Document.Asset).ConfigureAwait(true); // 開いているセッションを引き当てて保存・dirty 解除
                return true;
            }
        }

        /// <summary>開いていないレベル: ファイルから組んだ文書 → ファイルを書いてロード済みの実体を差し替える。</summary>
        private sealed class ReplaceEdit(EntityAssetFiles.OpenedLevel opened, IAssetEditHost assetHost)
            : EntityAssetEdit(opened.Document, opened.VirtualPath)
        {
            public override bool IsOpenInEditor => false;

            public override bool HasUnloadedExtensions => opened.HasExtensionData;

            public override async Task<bool> CommitAsync(bool save, CancellationToken cancellation = default)
            {
                if (!save)
                {
                    return false; // 開いていないレベルはメモリに残す先が無い(何も書かない)
                }
                opened.Document.Session.PrepareForSave();
                await assetHost.ReplaceAsync(opened.VirtualPath, opened.Level, opened.Header.AssetId, opened.Header.EditorMetadata, cancellation)
                    .ConfigureAwait(true);
                return true;
            }
        }
    }
}
