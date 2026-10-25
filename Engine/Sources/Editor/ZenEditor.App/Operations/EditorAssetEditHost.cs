using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Headless;

namespace ZenEditor.App.Operations
{
    /// <summary>
    /// エディタの確定の窓口(<see cref="IAssetEditHost"/>。Docs/Design/Operations.md §3.1。§6f.3 の段 1 で窓口ごと無くす予定)。
    /// op は**開いている(ロード済みの)共有実体**を書き換える = GUI の編集と同じ実体・同じ履歴。
    /// 保護は <see cref="AssetEditGuard"/>、後始末は <see cref="AssetEditCommitter"/>(どちらも zen.exe と共通)。メインスレッドで呼ぶ。
    /// </summary>
    internal sealed class EditorAssetEditHost(IContentMount mount, IAssetManager assets, AssetEditGuard guard, AssetEditCommitter committer) : IAssetEditHost
    {
        public string Name => OperationHosts.Editor;

        public async Task<AssetEdit<T>> OpenAsync<T>(string virtualPath, AssetOpenOptions? options = null, CancellationToken cancellation = default) where T : Asset
        {
            (string path, string real, AssetFileHeader header) = AssetEditPaths.Resolve(mount, virtualPath, typeof(T), options);
            AssetHandle<T> handle = await assets.LoadAssetAsync<T>(header.AssetId, cancellation).ConfigureAwait(true);
            if (!assets.TryGet(handle, out T asset))
            {
                throw AssetEditPaths.WrongType(virtualPath, typeof(T), options);
            }
            // ロードの await の後で検査する(待っている間にストロークが始まりうる)。ここから確定までは同じメインスレッドの 1 区間。
            guard.ThrowIfBusy(header.AssetId, virtualPath);
            return new LiveEdit<T>(committer, asset, path, real, header);
        }

        public async Task ReplaceAsync<T>(string virtualPath, T asset, AssetId id, string? editorMetadata, CancellationToken cancellation = default) where T : Asset
        {
            AssetEditPaths.Resolve(mount, virtualPath, typeof(T), null);
            // 先にロードを済ませる(進行中のロードがあれば合流する)。ロードの途中でファイルを書き換えると、置換前の実体が後から登録され、
            // その保存で置換が戻る。ロード済みにしておけば ReplaceAsync が確実に実体を差し替える。検査は await の後。
            await assets.LoadAssetAsync<T>(id, cancellation).ConfigureAwait(true);
            guard.ThrowIfReplaceBlocked(id, virtualPath);
            await assets.ReplaceAsync(id, asset, editorMetadata).ConfigureAwait(true); // 書いた直後なので dirty は付かない
            committer.NotifyObservers(asset);
        }

        private sealed class LiveEdit<T>(AssetEditCommitter committer, T asset, string virtualPath, string realPath, AssetFileHeader header)
            : AssetEdit<T>(asset, virtualPath, realPath, header) where T : Asset
        {
            public override Task<bool> CommitAsync(AssetCommit commit, CancellationToken cancellation = default) =>
                committer.CommitAsync(Asset, commit);
        }
    }
}
