using System;
using System.Collections.Generic;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations;
using ZenEditor.Operations.Headless;
using ZenEditor.UndoRedo;

namespace ZenEditor.App.Operations
{
    /// <summary>
    /// 対話的な編集(ブラシのストローク等)が、区間の間だけアセットを占有する印(UI スレッド専用)。占有中は op の書き込みを拒否する
    /// (ストロークは開始時の写しへ塗り、終了時に丸ごと差し替える = 途中で op が書くとその変更が消える。Operations.md §3.1)。
    /// </summary>
    internal sealed class AssetEditLocks
    {
        private sealed record Entry(string Reason, Func<bool>? TryFinishIdle);

        private readonly Dictionary<AssetId, Entry> _held = new();

        /// <summary>
        /// 占有する(同じアセットの二重占有は後勝ち)。Dispose で解放。<paramref name="tryFinishIdle"/> = 「区間がしばらく動いていなければ
        /// 今ここで確定して占有を解く」(解いたら true)。終了通知を取りこぼした区間が op を永久に塞がないための口。
        /// </summary>
        public IDisposable Acquire(AssetId id, string reason, Func<bool>? tryFinishIdle = null)
        {
            var entry = new Entry(reason, tryFinishIdle);
            _held[id] = entry;
            return new Release(this, id, entry);
        }

        /// <summary>占有中なら理由を返す。動いていない区間は先に確定させる(確定できたら占有なし)。</summary>
        public bool TryGetReason(AssetId id, out string reason)
        {
            reason = string.Empty;
            if (!_held.TryGetValue(id, out Entry? entry))
            {
                return false;
            }
            if (entry.TryFinishIdle?.Invoke() == true && !_held.ContainsKey(id))
            {
                return false;
            }
            reason = entry.Reason;
            return true;
        }

        private sealed class Release(AssetEditLocks owner, AssetId id, Entry entry) : IDisposable
        {
            public void Dispose()
            {
                // 後から同じアセットを占有し直した別の持ち主の印は消さない。
                if (owner._held.TryGetValue(id, out Entry? current) && ReferenceEquals(current, entry))
                {
                    owner._held.Remove(id);
                }
            }
        }
    }

    /// <summary>
    /// エディタの確定の窓口(<see cref="IAssetEditHost"/>。Docs/Design/Operations.md §3.1)。op は**開いている(ロード済みの)共有実体**を
    /// 書き換え、確定で dirty・Undo 1 段・表示への通知(<see cref="IAssetEditObserver"/>)・保存を行う = GUI の編集と同じ実体・同じ履歴。
    /// 呼ぶのは UI スレッド(アセットを書く op は UI スレッドで走る。<see cref="OperationDescriptor.Affinity"/>)。
    /// 編集タブが開いているアセット(型が直接の書き換えを許さないもの)と、ストローク中のアセットは拒否する。
    /// </summary>
    internal sealed class EditorAssetEditHost(
        IContentMount mount, IAssetManager assets, IAssetSessionRegistry sessions, IUndoRedo undo, AssetSerializer serializer,
        AssetEditLocks locks, IEnumerable<IAssetEditObserver> observers) : IAssetEditHost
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
            // ロードの await の後で検査する(待っている間にストロークやタブが始まりうる)。ここから確定までは同じ UI スレッドの 1 区間。
            ThrowIfBusy(header.AssetId, virtualPath);
            if (options?.AllowOpenSession != true && sessions.TryGet(header.AssetId, out _))
            {
                throw new OperationException($"{virtualPath} is open in an editor tab; the operation would be lost when that tab saves")
                {
                    Hint = options?.OpenSessionHint ?? "Close the asset's tab in the editor (save or discard its changes) and retry.",
                };
            }
            return new LiveEdit<T>(this, asset, path, real, header);
        }

        public async Task ReplaceAsync<T>(string virtualPath, T asset, AssetId id, string? editorMetadata, CancellationToken cancellation = default) where T : Asset
        {
            (_, string real, _) = AssetEditPaths.Resolve(mount, virtualPath, typeof(T), null);
            // 先にロードを済ませる(進行中のロードがあれば合流する)。ロードの途中でファイルを書き換えると、置換前の実体が後から登録され、
            // その保存で置換が戻る。ロード済みにしておけば、下の NotifyExternalOverwrite が確実に実体を差し替える。検査は await の後。
            await assets.LoadAssetAsync<T>(id, cancellation).ConfigureAwait(true);
            ThrowIfBusy(id, virtualPath);
            if (sessions.TryGet(id, out _))
            {
                throw new OperationException($"{virtualPath} is open in an editor tab; replacing it would be lost when that tab saves")
                    { Hint = "Close the asset's tab in the editor (save or discard its changes) and retry." };
            }
            if (assets.IsDirty(id))
            {
                throw new OperationException($"{virtualPath} has unsaved changes in the editor; replacing it would discard them")
                    { Hint = "Save the asset in the editor (File > Save All) and retry." };
            }
            File.WriteAllBytes(real, serializer.Write(asset, id, editorMetadata));
            assets.NotifyExternalOverwrite(id, asset); // ロード済みの実体を差し替え、保存の観測点(ホットリロード)を発火する
            Notify(asset);
        }

        private void ThrowIfBusy(AssetId id, string virtualPath)
        {
            if (locks.TryGetReason(id, out string reason))
            {
                throw new OperationException($"{virtualPath} is being edited in the editor ({reason})")
                    { Hint = "Finish the stroke in the editor (release the mouse button) and retry." };
            }
        }

        private void Touch(Asset asset, AssetId id)
        {
            if (sessions.TryGet(id, out IAssetSession session))
            {
                session.MarkDirty(); // 開いている編集セッションが dirty の真実(AssetManager はミラー)
            }
            else
            {
                assets.MarkDirty(id);
            }
            Notify(asset);
        }

        private void Notify(Asset asset)
        {
            foreach (IAssetEditObserver observer in observers)
            {
                observer.OnAssetEdited(asset);
            }
        }

        private async Task<bool> CommitAsync(Asset asset, AssetId id, AssetCommit commit)
        {
            Touch(asset, id);
            if (commit.Undo is { } undoChange && commit.Redo is { } redoChange)
            {
                // 履歴から呼ばれる側も同じ後始末(dirty・通知)を通す。
                undo.Push(commit.Label,
                    undo: () => { undoChange(); Touch(asset, id); },
                    redo: () => { redoChange(); Touch(asset, id); });
            }
            if (!commit.Save)
            {
                return false;
            }
            await assets.SaveAsync(asset).ConfigureAwait(true);
            return true;
        }

        private sealed class LiveEdit<T>(EditorAssetEditHost host, T asset, string virtualPath, string realPath, AssetFileHeader header)
            : AssetEdit<T>(asset, virtualPath, realPath, header) where T : Asset
        {
            public override Task<bool> CommitAsync(AssetCommit commit, CancellationToken cancellation = default) =>
                host.CommitAsync(Asset, Id, commit);
        }
    }
}
