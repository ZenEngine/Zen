using System;

namespace ZenEditor.Core.Assets
{
    /// <summary>アセットの dirty(未保存編集)状態が変わったとき。</summary>
    public readonly record struct AssetDirtyChanged(AssetId Id, bool IsDirty);

    public interface IAssetManager
    {
        // ===== Dirty(未保存編集)の id 索引ファサード =====
        // 真実は編集セッション(LevelDocument 等)側。ここは「id でブラウザ等が引く/購読する」ためのミラー。

        /// <summary>この id のアセットに未保存編集があるか。</summary>
        bool IsDirty(AssetId id);

        /// <summary>id を dirty にする(無効 id は無視)。新たに dirty 化したとき <see cref="DirtyChanged"/> 発火。</summary>
        void MarkDirty(AssetId id);

        /// <summary>id の dirty を解除する(保存後など)。状態が変わったとき <see cref="DirtyChanged"/> 発火。</summary>
        void ClearDirty(AssetId id);

        /// <summary>dirty 状態が変化したとき(コンテンツブラウザの未保存マーク等の同期用)。</summary>
        event Action<AssetDirtyChanged>? DirtyChanged;

        /// <summary>
        /// 型付き id からアセットを非同期にロードして実行時ハンドルを返す。重い Level 等を背景スレッドへ
        /// 逃がす。既にロード済み(同 id)なら再読込せずキャッシュ済みハンドルを返す(冪等)。
        /// id が解決できない/ディスク上の型が <typeparamref name="T"/> でない場合は無効ハンドル
        /// (<c>default</c>, <c>Id.IsValid==false</c>)を返す(例外は投げない)。
        /// </summary>
        Task<AssetHandle<T>> LoadAssetAsync<T>(
            AssetId<T> id, CancellationToken cancellationToken = default) where T : Asset;

        /// <summary>
        /// 編集中のアセットを .znasset へ保存する。開いているセッションを内部で引き当て、実型でシリアライズ
        /// して上書きし dirty を解除する。型に依らないので LevelAsset/テクスチャ/マテリアル等を同経路で保存。
        /// </summary>
        Task SaveAsync(Asset assetToSave);

        /// <summary>アセットが .znasset へ保存されたとき(id)。保存起点の同期(ホットリロード)用。</summary>
        event Action<AssetId>? Saved;

        AssetHandle<T> Register<T>(AssetId id, T asset) where T : Asset;

        bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : Asset;

        T Get<T>(AssetHandle<T> handle) where T : Asset;

        bool TryGetUntyped(AssetHandle handle, out Asset asset);
    }
}
