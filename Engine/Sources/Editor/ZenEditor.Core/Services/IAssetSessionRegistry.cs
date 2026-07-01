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
    }

    internal sealed class AssetSessionRegistry : IAssetSessionRegistry
    {
        private readonly Dictionary<AssetId, IAssetSession> _byId = new();

        public void Register(IAssetSession session)
        {
            if (session.AssetId.IsValid)
            {
                _byId[session.AssetId] = session;
            }
        }

        public void Unregister(AssetId id) => _byId.Remove(id);

        public bool TryGet(AssetId id, out IAssetSession session) => _byId.TryGetValue(id, out session!);
    }
}
