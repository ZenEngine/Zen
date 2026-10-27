using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>アセットの dirty(未保存編集)状態が変わったとき。</summary>
    public readonly record struct AssetDirtyChanged(AssetId Id, bool IsDirty);

    public interface IAssetManager
    {
        // ===== Dirty(未保存編集)の id 索引 =====
        // 所有権: 開いている編集セッション(EntityDocument 等)があればそれが真実で、ここはミラー
        // (セッション登録時に AssetManager が DirtyChanged を購読して自動同期する)。
        // セッションを持たない単純アセット(テクスチャ等)はこの索引が真実。
        // 編集コードは原則 MarkDirty を直接呼ばない — プロパティ編集の自動 dirty か、セッション経由で立てる。

        /// <summary>この id のアセットに未保存編集があるか。</summary>
        bool IsDirty(AssetId id);

        /// <summary>現在 dirty な全 id のスナップショット(Save All 用)。</summary>
        IReadOnlyCollection<AssetId> DirtyAssets { get; }

        /// <summary>id を dirty にする(無効 id は無視)。新たに dirty 化したとき <see cref="DirtyChanged"/> 発火。</summary>
        void MarkDirty(AssetId id);

        /// <summary>id の dirty を解除する(保存後など)。状態が変わったとき <see cref="DirtyChanged"/> 発火。</summary>
        void ClearDirty(AssetId id);

        /// <summary>dirty 状態が変化したとき(コンテンツブラウザの未保存マーク等の同期用)。</summary>
        event Action<AssetDirtyChanged>? DirtyChanged;

        /// <summary>
        /// 型付き id からアセットを非同期にロードして実行時ハンドルを返す。重い Level 等を背景スレッドへ
        /// 逃がす。既にロード済み(同 id)なら再読込せずキャッシュ済みハンドルを返す(冪等)。
        /// 同 id の読み込みが進行中なら合流する(二重デシリアライズしない)。
        /// id が解決できない/ディスク上の型が <typeparamref name="T"/> でない場合は無効ハンドル
        /// (<c>default</c>, <c>Id.IsValid==false</c>)を返す(例外は投げない)。
        /// </summary>
        Task<AssetHandle<T>> LoadAssetAsync<T>(
            AssetId id, CancellationToken cancellationToken = default) where T : Asset;

        /// <summary>
        /// 編集中のアセットを .znasset へ保存する。開いているセッションを内部で引き当て、実型でシリアライズ
        /// して上書きし dirty を解除する。型に依らないので LevelAsset/テクスチャ/マテリアル等を同経路で保存。
        /// ヘッダの編集用メタ(取り込みの記録など)はセッションが持つもの、無ければ今のファイルのものを引き継ぐ(保存で消えない)。
        /// </summary>
        Task SaveAsync(Asset assetToSave);

        /// <summary>
        /// <see cref="SaveAsync"/> を経ずに .znasset を直接上書きした経路(その場リインポート等)の事後処理。
        /// ロード済みキャッシュを <paramref name="reloaded"/> へ差し替え(null か未ロードなら差し替えない)、
        /// dirty/セッションを保存済みにし、<see cref="Saved"/> を発火してホットリロードへ繋ぐ。
        /// ディスクを直接書くコードは必ずこれを呼ぶこと(キャッシュ/バッジ/ランタイムの取り残し防止)。
        /// </summary>
        void NotifyExternalOverwrite(AssetId id, Asset? reloaded = null);

        /// <summary>
        /// 既存のアセットを、同じ id の**新しい実体**で置き換える(中身を作り直す op 用: 書き出し → ロード済みならキャッシュを差し替え →
        /// dirty 解除 → <see cref="Saved"/>)。**同期**(書き出しと差し替えの間に await を挟まない = 呼び出し側の検査からここまでがメインスレッドの 1 区間)。
        /// 開いているタブ・未保存の変更・進行中のロードの検査は呼び出し側(確定の手前)の責任。
        /// </summary>
        void Replace(AssetId id, Asset asset, string? editorMetadata);

        /// <summary>アセットが .znasset へ保存されたとき(id)。保存起点の同期(ホットリロード)用。</summary>
        event Action<AssetId>? Saved;

        AssetHandle<T> Register<T>(AssetId id, T asset) where T : Asset;

        bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : Asset;

        T Get<T>(AssetHandle<T> handle) where T : Asset;

        bool TryGetUntyped(AssetHandle handle, out Asset asset);
    }
}
