using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// 開いている編集セッション(<see cref="IAssetSession"/>)を AssetId で引けるレジストリ。
    /// 各エディタ(シーン/テクスチャ/マテリアル…)は開いたら自分のセッションを登録し、閉じたら外す。
    /// コンテンツブラウザ等は id からセッションを引いて <see cref="IAssetManager.SaveAsync"/> へ渡す(型非依存)。
    /// </summary>
    public interface IAssetSessionRegistry
    {
        /// <summary>セッションを登録する(同 id は置き換え。無効 id は無視)。</summary>
        void Register(IAssetSession session);

        /// <summary>id のセッションを登録解除する。</summary>
        void Unregister(AssetId id);

        /// <summary>id の開いているセッションを引く。</summary>
        bool TryGet(AssetId id, out IAssetSession session);

        /// <summary>セッションが登録されたとき。<see cref="AssetManager"/> が dirty ミラー配線に使う。</summary>
        event System.Action<IAssetSession>? SessionRegistered;

        /// <summary>セッションが外れたとき(明示解除のほか、同 id 置き換え時の旧セッションも通知される)。</summary>
        event System.Action<IAssetSession>? SessionUnregistered;
    }

    internal sealed class AssetSessionRegistry : IAssetSessionRegistry
    {
        private readonly Dictionary<AssetId, IAssetSession> _byId = new();

        public event System.Action<IAssetSession>? SessionRegistered;

        public event System.Action<IAssetSession>? SessionUnregistered;

        public void Register(IAssetSession session)
        {
            if (!session.AssetId.IsValid)
            {
                return;
            }
            if (_byId.TryGetValue(session.AssetId, out IAssetSession? existing))
            {
                if (ReferenceEquals(existing, session))
                {
                    return;
                }
                SessionUnregistered?.Invoke(existing); // 同 id 置き換え: 旧セッションの配線を先に外させる
            }
            _byId[session.AssetId] = session;
            SessionRegistered?.Invoke(session);
        }

        public void Unregister(AssetId id)
        {
            if (_byId.Remove(id, out IAssetSession? removed))
            {
                SessionUnregistered?.Invoke(removed);
            }
        }

        public bool TryGet(AssetId id, out IAssetSession session) => _byId.TryGetValue(id, out session!);
    }
}
