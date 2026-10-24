using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// アセットの<b>メタデータ索引</b>(read 専用)。仮想パス/安定 id から <see cref="AssetRecord"/>
    /// (位置 + AssetId + 型 ID)を引く。ディレクトリツリーの列挙/監視/変更は <see cref="IContentStore"/>。
    /// </summary>
    public interface IAssetRegistry
    {
        /// <summary>索引済みの全アセット(フォルダを除く)を列挙する。ディスク再読みなし。</summary>
        IEnumerable<AssetRecord> Enumerate();

        /// <summary>
        /// 封筒に取り込み記録(ソース)を持つアセットを列挙する(ディスク再読みなし)。ソースの外部更新検知が
        /// 「どのソースを見張るか」を台帳に頼らず索引から引くための入口。既定 = なし(索引を持たない実装)。
        /// </summary>
        IEnumerable<ImportedAssetRecord> EnumerateImported() => System.Array.Empty<ImportedAssetRecord>();

        /// <summary>
        /// 仮想パスからアセットのメタ(<see cref="AssetRecord"/>)を走査済み索引から引く
        /// (ディスク再読みなし)。フォルダ・未知パスは false。
        /// </summary>
        bool TryGetAsset(string virtualPath, out AssetRecord record);

        /// <summary>安定 id からアセットのメタを引く(逆引き)。未知 id は false。</summary>
        bool TryGetAsset(AssetId id, out AssetRecord record);

        /// <summary>安定 id からアセットのメタを引く。未知 id は例外(保存先が必ず在る前提の保存経路用)。</summary>
        AssetRecord GetAsset(AssetId id) =>
            TryGetAsset(id, out AssetRecord record)
                ? record
                : throw new System.Collections.Generic.KeyNotFoundException($"No asset for id {id}.");
    }
}
