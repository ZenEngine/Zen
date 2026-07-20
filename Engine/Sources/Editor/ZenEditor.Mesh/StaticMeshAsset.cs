using System.Collections.Generic;
using System.ComponentModel;
using ZenEditor.Core.Serialization;
using ZenEditor.Material;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// マテリアル slot 1 個(UE の ImportedMaterialSlotName に相当する名前付き割当)。
    /// ImportedName は FBX 側のマテリアル名 = 再 import 時のマージキー(順序ではなく名前で対応を保つ)。
    /// </summary>
    public sealed class StaticMaterialSlot
    {
        [ZnProperty]
        public string ImportedName { get; set; } = string.Empty;

        [ZnProperty]
        public AssetId<MaterialAsset> Material { get; set; }
    }

    /// <summary>
    /// StaticMesh のオーサリングアセット。**アセット自身がマテリアル slot を所有**し、
    /// ImportMap は Dependency Visitor が <see cref="Materials"/> から機械生成する。
    ///
    /// source .znasset = ZTFS payload(このクラス)+ bulk[0] = ImportedMeshGeometry blob
    /// (native 生成の不透明ジオメトリ。C# は中身を解釈しない)。
    /// cook(<see cref="StaticMeshCooker"/> → Zen-MeshCookHost.dll)が geometry を読み、
    /// <see cref="Materials"/>(永続順 guid)+<see cref="ImportedMaterialSlotMap"/> を渡して
    /// ZPRB MeshProduct(defaultMaterials 込み)へ焼く。runtime は product しか読まない。
    /// </summary>
    // wire ID は native の kStaticMeshAssetTypeId(MeshCook/RenderMesh.h)と一致させる。
    // source(ZTFS payload)と product(ZPRB payload)は同じ typeId で、payload magic で区別される。
    [AssetType(0x4853544Du)]
    public sealed class StaticMeshAsset : Asset, IAssetWithSourceBulk
    {
        [Browsable(false)]
        [ZnProperty]
        public string Name { get; set; } = string.Empty;

        /// <summary>
        /// 永続マテリアル slot(消えた ImportedName の slot も保持=UE 流。並べ替えない)。
        /// index がランタイムの materialSlot(product の defaultMaterials/submesh.materialSlot)と一致する。
        /// </summary>
        [ZnProperty]
        public List<StaticMaterialSlot> Materials { get; set; } = new();

        /// <summary>
        /// 今回 import されたジオメトリの slot index → <see cref="Materials"/> の永続 index。
        /// FBX 側で slot が削除/並べ替えされても、cook がこの map で submesh.materialSlot を
        /// 永続 index へ変換するため、ユーザー割当とコンポーネント上書きがずれない。
        /// </summary>
        [Browsable(false)]
        [ZnProperty]
        public List<uint> ImportedMaterialSlotMap { get; set; } = new();

        // bulk マーカー(ImportedMeshGeometry blob)。C# は不透明に運ぶだけ(TextureAsset と同型)。
        [Browsable(false)]
        public AssetBulkData? Geometry { get; set; }

        public AssetBulkData? SourceBulk => Geometry;

        public void AttachSourceBulk(AssetBulkData bulk) => Geometry = bulk;
    }
}
