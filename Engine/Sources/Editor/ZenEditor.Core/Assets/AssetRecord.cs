namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// アセット索引(<see cref="IAssetRegistry"/>)が返すメタデータ値。アセット1件の不変スナップショット。
    /// 位置(<see cref="Path"/>=仮想パス)+ 安定 id(<see cref="AssetId"/>)+ 型 ID(<see cref="TypeId"/>)。
    /// 将来は依存(Imports/SoftReferences)等を足す。UE の FAssetData 相当の値型。
    /// </summary>
    public readonly record struct AssetRecord(string Path, AssetId AssetId, uint TypeId);
}
