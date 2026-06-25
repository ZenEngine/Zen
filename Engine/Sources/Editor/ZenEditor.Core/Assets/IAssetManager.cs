namespace ZenEditor.Core.Assets
{
    public interface IAssetManager
    {
        /// <summary>
        /// 型付き id からアセットを非同期にロードして実行時ハンドルを返す。重い World 等を背景スレッドへ
        /// 逃がす。既にロード済み(同 id)なら再読込せずキャッシュ済みハンドルを返す(冪等)。
        /// id が解決できない/ディスク上の型が <typeparamref name="T"/> でない場合は無効ハンドル
        /// (<c>default</c>, <c>Id.IsValid==false</c>)を返す(例外は投げない)。
        /// </summary>
        System.Threading.Tasks.Task<AssetHandle<T>> LoadAssetAsync<T>(
            AssetId<T> id, System.Threading.CancellationToken cancellationToken = default) where T : IAsset;

        AssetHandle<T> Register<T>(AssetId id, T asset) where T : IAsset;

        bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : IAsset;

        T Get<T>(AssetHandle<T> handle) where T : IAsset;

        bool TryGetUntyped(AssetHandle handle, out IAsset asset);
    }
}
