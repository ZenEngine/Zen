using CommunityToolkit.Mvvm.ComponentModel;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// エディタが扱うアセットの基底。型は <c>GetType()</c> で扱い、wire 用 ID への変換は
    /// <see cref="AssetTypeKey"/> がシリアライズ境界で行う。プロパティ編集の通知のため
    /// <see cref="ObservableObject"/> を基底にする(派生は <c>[ObservableProperty]</c> を使える)。
    /// <para>
    /// identity(<see cref="AssetId"/>)を自身が持つ。ロード/登録時に Core が注入する。get のみ(setter 無し)
    /// なので <see cref="Serialization.TaggedBinarySerializer"/> の payload には焼かれない(id はヘッダ側)。
    /// </para>
    /// </summary>
    public abstract class Asset : ObservableObject
    {
        private AssetId _assetId;

        /// <summary>このアセットの安定 id(.znasset ヘッダ由来)。ロード/登録時に設定される。未確定は Empty。</summary>
        public AssetId AssetId => _assetId;

        /// <summary>id を設定する(Core 内部のロード/登録経路のみ)。</summary>
        internal void SetAssetId(AssetId id) => _assetId = id;

        /// <summary>
        /// アセット型の現行版。作り方(import ロジック/出力フォーマット)を変えたら上げる。
        /// 保存時に <see cref="AssetFileHeader.SchemaVersion"/> へ焼き、これが上がった既存アセットは再インポート対象。
        /// </summary>
        public virtual int Version => 1;
    }
}
