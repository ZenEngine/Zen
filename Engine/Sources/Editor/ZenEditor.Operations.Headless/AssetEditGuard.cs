using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// アセットを書く op の保護(Operations.md §6f.3「段 1 の契約」)。ハンドラは **ロードを待ってから**(進行中のロードには合流してから)
    /// これを通し、検査 → 書き換え → 確定の間に await を挟まない。読み取りには掛けない。
    /// 条件は UE / Unity にも相当物があるものだけ: 操作の途中(ストロークの占有)と、実体を作り直す置き換えでの未保存の変更。
    /// 「編集タブが開いている」は条件にしない — op はエディタと同じ共有実体(<see cref="IAssetManager"/> がロードしたもの)を書き、
    /// 開いているエディタはその実体に追従するのが規則(追従しないエディタはそのエディタの不具合)。
    /// </summary>
    public sealed class AssetEditGuard(IAssetManager assets, IAssetSessionRegistry sessions, AssetEditLocks locks)
    {
        /// <summary>ストロークなどの対話的な編集が占有している間は書かない(途中で書くと区間の終わりに消える)。</summary>
        public void ThrowIfBusy(AssetId id, string virtualPath)
        {
            if (locks.TryGetReason(id, out string reason))
            {
                throw new OperationException($"{virtualPath} is being edited in the editor ({reason})")
                    { Hint = "Finish the stroke in the editor (release the mouse button) and retry." };
            }
        }

        /// <summary>
        /// 実体を作り直す置き換え(<see cref="IAssetManager.ReplaceAsync"/>)の手前。ストローク中に加え、編集タブが開いている
        /// (タブは古い実体を持ち続け、その保存で置き換えが戻る)・未保存の変更がある(捨ててしまう)場合は拒否する。
        /// </summary>
        public void ThrowIfReplaceBlocked(AssetId id, string virtualPath)
        {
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
        }
    }
}
