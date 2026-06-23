namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ソースの bulk(正規化ピクセルなど)を .znasset に埋め込むアセットが実装する。
    /// serializer は型を知らずに、このマーカー経由で bulk の出し入れを行う。null は bulk 無し。
    /// </summary>
    public interface IAssetWithSourceBulk
    {
        /// <summary>保存する bulk(write 時に serializer が取り出す)。無ければ null。</summary>
        AssetBulkData? SourceBulk { get; }

        /// <summary>read 時に serializer が遅延 bulk を差し戻す(ピクセル等の再配線)。</summary>
        void AttachSourceBulk(AssetBulkData bulk);
    }
}
