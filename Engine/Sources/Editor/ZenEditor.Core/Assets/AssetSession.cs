using System;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 開いている 1 アセットの編集セッション(型に依らない面)。id・asset・未保存状態を内包し、
    /// 保存側(<see cref="IAssetManager.SaveAsync"/>)はこれだけ受け取れば書き出せる。
    /// </summary>
    public interface IAssetSession
    {
        /// <summary>編集中アセットの安定 id(保存先の解決とヘッダ焼き込みに使う)。</summary>
        AssetId AssetId { get; }

        /// <summary>編集中アセット本体(実型)。シリアライズ対象。</summary>
        Asset Asset { get; }

        /// <summary>.znasset ヘッダへ焼くエディタメタ(任意)。</summary>
        string? EditorMetadata { get; }

        /// <summary>未保存編集があるか(このセッションが dirty の真実)。</summary>
        bool IsDirty { get; }

        /// <summary>保存完了を伝える(dirty を解除)。<see cref="IAssetManager.SaveAsync"/> が書き込み後に呼ぶ。</summary>
        void MarkSaved();
    }

    /// <summary>
    /// 汎用の編集セッション。型付きの <see cref="Asset"/> と未保存状態を持つ再利用可能な土台。
    /// LevelAsset / テクスチャ / マテリアル等の各エディタは、これを合成(has-a)して自分のモデルに
    /// dirty と保存の口を足す。
    /// </summary>
    public sealed class AssetSession<TAsset> : IAssetSession where TAsset : Asset
    {
        public TAsset Asset { get; }

        public string? EditorMetadata { get; }

        public bool IsDirty { get; private set; }

        // identity の正本は Asset。セッションは保持せず導出する(二重管理しない)。id はロード/作成側が Asset に載せる。
        public AssetId AssetId => Asset.AssetId;

        Asset IAssetSession.Asset => Asset;

        /// <summary>dirty 状態が変わったとき(未保存マークの同期などに購読する)。</summary>
        public event Action<bool>? DirtyChanged;

        public AssetSession(TAsset asset, string? editorMetadata = null)
        {
            Asset = asset ?? throw new ArgumentNullException(nameof(asset));
            EditorMetadata = editorMetadata;
        }

        /// <summary>未保存にする(既に dirty なら何もしない)。</summary>
        public void MarkDirty() => SetDirty(true);

        /// <summary>保存済み(未保存状態を解除)にする。</summary>
        public void MarkSaved() => SetDirty(false);

        private void SetDirty(bool dirty)
        {
            if (IsDirty != dirty)
            {
                IsDirty = dirty;
                DirtyChanged?.Invoke(dirty);
            }
        }
    }
}
