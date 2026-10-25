using System.Collections.Generic;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// 共有実体を書き換えた op の後始末(Operations.md §6f.3)。dirty(開いているセッションがあればそれが真実、無ければ
    /// <see cref="IAssetManager"/>)→ 表示への通知(<see cref="IAssetEditObserver"/>)→ Undo 1 段(履歴から戻す側も同じ後始末)→ 保存。
    /// エディタでも zen.exe でも同じ(zen.exe は観測者が居ないだけ)。メインスレッドで呼ぶ。
    /// </summary>
    public sealed class AssetEditCommitter(
        IAssetManager assets, IAssetSessionRegistry sessions, IUndoRedo undo, IEnumerable<IAssetEditObserver> observers)
    {
        /// <summary>中身が変わった印を付けて表示へ知らせる(確定・Undo・Redo の 3 か所から同じものを呼ぶ)。</summary>
        public void MarkEdited(Asset asset)
        {
            AssetId id = asset.AssetId;
            if (sessions.TryGet(id, out IAssetSession session))
            {
                session.MarkDirty(); // 開いている編集セッションが dirty の真実(AssetManager はミラー)
            }
            else
            {
                assets.MarkDirty(id);
            }
            NotifyObservers(asset);
        }

        /// <summary>表示へ知らせるだけ(置き換えのように、保存済みの状態で中身が変わったとき。dirty は付けない)。</summary>
        public void NotifyObservers(Asset asset)
        {
            foreach (IAssetEditObserver observer in observers)
            {
                observer.OnAssetEdited(asset);
            }
        }

        /// <summary>
        /// 変更を確定する。戻り値 = 保存したか。<paramref name="editorMetadata"/> = 開いたときのヘッダの編集用メタ(取り込みの記録など)。
        /// GUI のセッションが無いアセットは、保存の間だけ**一時セッション**を登録してこれを焼き直す(無いと保存でメタが消える)。
        /// </summary>
        public async Task<bool> CommitAsync(Asset asset, AssetCommit commit, string? editorMetadata = null)
        {
            MarkEdited(asset);
            if (commit.Undo is { } undoChange && commit.Redo is { } redoChange)
            {
                undo.Push(commit.Label,
                    undo: () => { undoChange(); MarkEdited(asset); },
                    redo: () => { redoChange(); MarkEdited(asset); });
            }
            if (!commit.Save)
            {
                return false;
            }
            AssetId id = asset.AssetId;
            if (sessions.TryGet(id, out _))
            {
                await assets.SaveAsync(asset).ConfigureAwait(true);
                return true;
            }
            var temporary = new AssetSession<Asset>(asset, editorMetadata);
            sessions.Register(temporary);
            try
            {
                await assets.SaveAsync(asset).ConfigureAwait(true);
            }
            finally
            {
                sessions.Unregister(id); // 解除しても dirty は残らない(保存で解除済み)
            }
            return true;
        }
    }
}
