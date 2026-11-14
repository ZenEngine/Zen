using System.Collections.Generic;
using System.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Material;
using ZenEditor.Reflection.Config;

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
        public HardAssetId<MaterialAsset> Material { get; set; }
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
    /// <summary>既定コリジョン方針(C++ <c>CollisionDefaultPolicy</c> と同番号・wire 値凍結)。</summary>
    public enum StaticMeshCollisionDefault
    {
        Auto = 0,
        None = 1,
        Simple = 2,
        Complex = 3,
    }

    /// <summary>
    /// 簡約の品質の段(C++ <c>zen::MeshReductionQuality</c> と同番号・wire 値凍結。Docs/Design/MeshReduction.md)。
    /// </summary>
    public enum StaticMeshReductionQuality
    {
        /// <summary>既定の簡約器(速い)。</summary>
        Standard = 0,
        /// <summary>ウェッジごとの二次形式 + 最適配置の簡約器。同じ許容誤差でより少ない三角形になるが、cook の CPU 時間が数倍で頂点が増える。</summary>
        High = 1,
    }

    [AssetType("Zen.StaticMesh")]
    public sealed class StaticMeshAsset : Asset, IAssetLocalBounds
    {
        /// <summary>要約(import 時に機械生成)の bounds。World Partition の cook がセルの所属と格子に使う。要約が無ければ false。</summary>
        public bool TryGetLocalBounds(out System.Numerics.Vector3 min, out System.Numerics.Vector3 max)
        {
            MeshSummary s = Summary;
            min = new System.Numerics.Vector3(s.BoundsMinX, s.BoundsMinY, s.BoundsMinZ);
            max = new System.Numerics.Vector3(s.BoundsMaxX, s.BoundsMaxY, s.BoundsMaxZ);
            return !s.IsEmpty;
        }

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

        // ===== simple コリジョン(凸包)=====
        // 生成はエディタの明示操作(メッシュプレビューの Generate。CoACD)で、結果はこのソースアセットが
        // 真実として保持する。cook は product へ詰め替えるだけ(生成しない)。

        /// <summary>
        /// 描画トライメッシュを simple コリジョンとして使う(建築・地形向けの明示 opt-in)。
        /// 既定 OFF: 凸包未生成のメッシュは**コリジョン無し**(すり抜け。simple のみがシミュレーション対象)。
        /// </summary>
        [DisplayName("Use Complex Collision As Simple")]
        [Description("描画トライメッシュを当たり判定に使う(Static専用・建築/地形向け)。既定OFF=凸包未生成ならコリジョン無し")]
        [ZnProperty]
        public bool CollisionUseComplexAsSimple { get; set; }

        /// <summary>
        /// 既定コリジョン方針(Collision.md §3-1)。配置側の MeshCollider が AssetDefault のときの解決先。
        /// Auto = 凸包があれば Simple → 無く UseComplexAsSimple なら Complex → None(従来の挙動)。
        /// 値は C++ <c>CollisionDefaultPolicy</c> と同番号で product へ焼かれる。
        /// </summary>
        [DisplayName("Collision Default")]
        [Description("既定の当たり判定: Auto=凸包優先(従来) / None=当てない / Simple=凸包 / Complex=トライメッシュ(Static専用)")]
        [ZnProperty]
        public StaticMeshCollisionDefault CollisionDefault { get; set; } = StaticMeshCollisionDefault.Auto;

        /// <summary>
        /// タンジェントを import 値(ZMGI に焼かれたオーサリング済み接線)にする。
        /// 既定 false = cook が MikkTSpace で再計算(派生データの真実は cook 側 —
        /// ツール更新の再 cook だけで全メッシュへ自動反映され、再 import を要求しない)。
        /// DCC 側のカスタム接空間(スタイライズド法線等)を厳密に持ち込みたいメッシュだけ true にする。
        /// </summary>
        [DisplayName("Use Imported Tangents")]
        [Description("タンジェントを import 値にする(既定OFF=cookがMikkTSpaceで再計算)。DCCのカスタム接空間を持ち込む場合のみON")]
        [ZnProperty]
        public bool UseImportedTangents { get; set; }

        /// <summary>
        /// 植生向け LOD(集合体簡約)。葉・小枝のように互いに頂点を共有しない小要素の集合を、辺縮約ではなく
        /// 「近接要素の統合(面積保存)」で粗くする。既定 false = 通常簡約(建築/プロップ)。
        /// 通常簡約は孤立した葉を段階的に細らせられず最粗段で丸ごと消す(Foliage.md M0 の計測)。
        /// </summary>
        [DisplayName("Aggregate LOD (Foliage)")]
        [Description("植生向けLOD: 葉など非連結の小要素を面積保存で統合して粗くする(既定OFF=通常簡約。木・低木でON)")]
        [ZnProperty]
        public bool AggregateLod { get; set; }

        /// <summary>
        /// 元の三角形のうち最も細かい段(LOD0)に残す割合(0 &lt; x &lt; 1 で有効。1 = 全部 = 既定)。
        /// cook がサブメッシュごとに通常の簡約でこの割合まで落としてから DAG を作る(サブメッシュ境界は固定)。
        /// 元メッシュが見た目に対して細かすぎる資産(写真計測・プロキシ)で、最も細かい段ごと軽くする明示の設定。
        /// 集合体(AggregateLod)では無視する。MeshletCookQuality.md §116.6。
        /// </summary>
        [DisplayName("LOD0 Keep Ratio")]
        [Description("最も細かい段(LOD0)に残す元の三角形の割合(0.05〜1。1 = 元のまま)。細かすぎる元メッシュを最細段ごと軽くする。集合体LODでは無視")]
        [Min(0.05)]
        [Max(1)]
        [ZnProperty]
        public float Lod0KeepRatio { get; set; } = 1.0f;

        /// <summary>
        /// 簡約の品質の段(既定 Standard = 従来の cook)。High は同じ許容誤差でより少ない三角形・より良い陰影になる簡約器を使う
        /// (cook の CPU 時間が数倍・製品の頂点が増える)。集合体(AggregateLod)の統合には効かない。Docs/Design/MeshReduction.md。
        /// </summary>
        [DisplayName("Reduction Quality")]
        [Description("簡約の品質の段。Standard = 既定(速い)。High = 同じ許容誤差でより少ない三角形・より良い陰影(cook が数倍遅く、頂点が増える)")]
        [ZnProperty]
        public StaticMeshReductionQuality ReductionQuality { get; set; } = StaticMeshReductionQuality.Standard;

        /// <summary>分解の許容凹み(CoACD threshold)。小さいほどハルが増え形状に忠実(生成が遅くなる)。</summary>
        [DisplayName("Collision Threshold")]
        [Description("凸包分解の許容凹み(0.01〜1)。小さいほど忠実・ハル数増")]
        [ZnProperty]
        public float CollisionThreshold { get; set; } = 0.05f;

        /// <summary>ハル数上限(0 = 無制限)。</summary>
        [DisplayName("Collision Max Hulls")]
        [Description("凸包の最大数(0 = 無制限)")]
        [ZnProperty]
        public int CollisionMaxHulls { get; set; }

        /// <summary>ハルあたりの頂点上限(物理エンジン上限 256)。</summary>
        [DisplayName("Collision Hull Vertex Limit")]
        [Description("ハルあたりの頂点数上限(4〜256)")]
        [ZnProperty]
        public int CollisionHullVertexLimit { get; set; } = 64;

        /// <summary>生成済みハルの点列(float3 連結・ハル順)。Generate の出力(手編集しない)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public List<float> CollisionHullPoints { get; set; } = new();

        /// <summary>ハルごとの点数(サイズ = ハル数)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public List<uint> CollisionHullPointCounts { get; set; } = new();

        /// <summary>ワイヤ可視化用の三角形リスト(ハル順連結・ハルローカル index。物理は使わない)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public List<uint> CollisionHullIndices { get; set; } = new();

        /// <summary>ハルごとのインデックス数(サイズ = ハル数)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public List<uint> CollisionHullIndexCounts { get; set; } = new();

        // 宣言的 bulk スロット(ImportedMeshGeometry blob)。ストレージ実装(byte[] の箱)。
        // AssetBulkData 型は payload から自動除外され、BulkNames("Geometry")で束縛される。
        // **利用者はこれを直接読まず <see cref="Source"/>(型付き API)を使う**(AssetSystemV2_BulkApi.md)。
        [Browsable(false)]
        [ZnProperty]
        public AssetBulkData? Geometry { get; set; }

        /// <summary>要約(頂点/三角形/サブメッシュ数・bounds)。import 時に機械生成。bulk を開かずに読める。</summary>
        [Browsable(false)]
        [ZnProperty]
        public MeshSummary Summary { get; set; } = new();

        /// <summary>Geometry bulk の ContentHash(小文字 hex)。空 = 旧アセット。鮮度判定(要約/サムネ/cook)の鍵。</summary>
        [Browsable(false)]
        [ZnProperty]
        public string GeometryHash { get; set; } = string.Empty;

        /// <summary>メッシュソースの型付き正面玄関(読み=ビュー / 書き=ビルダー / 要約・ハッシュ)。</summary>
        [Browsable(false)]
        public MeshSourceData Source => new(this);
    }
}
