using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// シーンインポートのメッシュ組み立て役。**最終 .znasset の所有者は C#** — native tool は
    /// geometry artifact(ImportedMeshGeometry blob)の生成者にすぎず、ZTFS payload・GUID 採番・
    /// ImportMap(Visitor 機械生成)を含む最終アセットはここが書く。
    /// 実装は ZenEditor.Mesh(StaticMeshAsset/SkinnedMeshAsset を知る側)。
    /// </summary>
    public interface ISceneMeshComposer
    {
        /// <summary>
        /// 新規メッシュアセットを組んで content へ書く。slots は imported slot 順
        /// (ImportedName, 割当マテリアル。未解決は無効 id)。skinned=true なら skeleton 必須。
        /// geometryLods = 離散 LOD(LOD1..。skinned のみ・個数任意。SkinnedMeshLod.md)。
        /// 戻り値 = 採番した AssetId(失敗は null)。
        /// </summary>
        AssetId? ComposeInto(string targetFolderVirtual, string assetFileName, string nodeName,
            byte[] geometryBytes, bool skinned, AssetId skeleton,
            IReadOnlyList<(string ImportedName, AssetId Material)> slots,
            IReadOnlyList<byte[]>? geometryLods = null);

        /// <summary>
        /// 再 import(in-place): 既存アセットを読み、ImportedName でマテリアル slot をマージ
        /// (割当保持・新名追加・消滅名保持)し、geometry bulk(LOD 込み)を差し替えて
        /// **同一 AssetId** で焼き直す。importedNames は今回のジオメトリの imported slot 順。
        /// </summary>
        bool MergeReimport(string existingRealPath, byte[] geometryBytes, IReadOnlyList<string> importedNames,
            IReadOnlyList<byte[]>? geometryLods = null);
    }
}
