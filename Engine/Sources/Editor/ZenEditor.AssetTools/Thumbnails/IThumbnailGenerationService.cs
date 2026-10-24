using ZenEditor.Core.Assets;

namespace ZenEditor.AssetTools
{
    /// <summary>
    /// サムネイル生成の要求口。ランタイム描画(StaticMesh / Prefab / Material 等)と、エディタ内で描ける型
    /// (<see cref="ILocalThumbnailRenderer"/>。カーブ等 = ランタイム不要・保存のたびに描き直す)の両方を受ける。
    /// テクスチャは import 時にソース縮小で焼く(IAssetWithThumbnail)ため対象外。
    /// 実装は App 層(Ipc / SceneSync を所有する側)が DI 登録する。結果は
    /// <see cref="IThumbnailService.Invalidate"/> 経由で表示側に届く(このサービスに完了通知は無い)。
    /// </summary>
    public interface IThumbnailGenerationService
    {
        /// <summary>ランタイムが起動中で要求を受けられるか(メニューの有効化等)。</summary>
        bool IsAvailable { get; }

        /// <summary>この型のサムネイルを生成できるか(ランタイム描画 or エディタ内の描き手)。</summary>
        bool CanGenerate(AssetTypeId typeId);

        /// <summary>今すぐ生成できるか(エディタ内で描ける型は常に、ランタイム描画の型はランタイム起動中だけ)。</summary>
        bool CanGenerateNow(AssetTypeId typeId) => CanGenerate(typeId) && IsAvailable;

        /// <summary>
        /// サムネイル描画を要求する(UI スレッド限定)。自動要求(<paramref name="userInitiated"/>=false)
        /// はアセット×ランタイムセッション単位で dedupe される(失敗はランタイム無応答=同一セッション中は
        /// 再要求しない)。userInitiated=true は dedupe をバイパスして再生成する。
        /// ランタイム未接続中の要求はキューされ、接続時にまとめて送られる。
        /// </summary>
        void Request(AssetId id, AssetTypeId typeId, bool userInitiated = false);
    }
}
