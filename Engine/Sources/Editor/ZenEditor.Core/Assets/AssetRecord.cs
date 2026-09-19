namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// アセット索引(<see cref="IAssetRegistry"/>)が返すメタデータ値。アセット1件の不変スナップショット。
    /// 位置(<see cref="Path"/>=仮想パス)+ 安定 id(<see cref="AssetId"/>)+ 型 ID(<see cref="TypeId"/>)。
    /// 将来は依存(Imports/SoftReferences)等を足す。UE の FAssetData 相当の値型。
    /// </summary>
    public readonly record struct AssetRecord(string Path, AssetId AssetId, AssetTypeId TypeId);

    /// <summary>取り込み由来のアセット: <see cref="AssetRecord"/> + 封筒に記録されたソースの可搬参照(<see cref="SourceRef.Encode"/> 形式。絶対パスは <see cref="ISourceRootRegistry.TryResolvePortable"/>)。</summary>
    public readonly record struct ImportedAssetRecord(string Path, AssetId AssetId, AssetTypeId TypeId, string Source);
}
