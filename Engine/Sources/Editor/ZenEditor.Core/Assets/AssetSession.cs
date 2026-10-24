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

        /// <summary>未保存にする。編集(document の変更コマンド/プロパティ自動 dirty)はここへ集約される。</summary>
        void MarkDirty();

        /// <summary>保存完了を伝える(dirty を解除)。<see cref="IAssetManager.SaveAsync"/> が書き込み後に呼ぶ。</summary>
        void MarkSaved();

        /// <summary>
        /// **シリアライズの直前**に呼ばれる(<see cref="IAssetManager.SaveAsync"/> の契約)。
        /// 編集モデルにしか存在しない状態を、アセットの永続フィールドへ退避する最後の機会。
        /// 例: <see cref="EntityDocument"/> が拡張(<see cref="IEntityDocumentExtension"/>)に
        /// 派生ツリーからブロブを作らせる —— この後の直列化は派生を除外するので、ここで書かないと消える。
        /// 既定は no-op。
        /// </summary>
        void PrepareForSave()
        {
        }

        /// <summary>
        /// dirty 状態が変わったとき。<see cref="AssetManager"/> がセッション登録時にこれを購読し、
        /// id 索引(コンテンツブラウザの未保存バッジ用ミラー)を自動で同期する。
        /// </summary>
        event Action<bool>? DirtyChanged;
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

        /// <summary>
        /// シリアライズ直前に走らせる処理(<see cref="IAssetSession.PrepareForSave"/>)。
        /// 編集モデル側(document)が設定する。null なら何もしない。
        /// </summary>
        public Action? PrepareForSaveHook { get; set; }

        void IAssetSession.PrepareForSave() => PrepareForSaveHook?.Invoke();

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
