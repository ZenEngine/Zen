using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// 対話的な編集(ブラシのストローク等)が、区間の間だけアセットを占有する印(メインスレッド専用)。占有中は op の書き込みを拒否する
    /// (ストロークは開始時の写しへ塗り、終了時に丸ごと差し替える = 途中で op が書くとその変更が消える。Operations.md §3.1)。
    /// zen.exe には対話的な編集が無いので常に空。
    /// </summary>
    public sealed class AssetEditLocks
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
}
