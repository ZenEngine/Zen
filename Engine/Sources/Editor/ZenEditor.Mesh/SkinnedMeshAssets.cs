using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// SkinnedMesh のオーサリングアセット(StaticMeshAsset と同形+Skeleton 参照)。
    /// source = ZTFS payload(このクラス)+ bulk[0] = ImportedMeshGeometry(skinned)blob。
    /// **Skeleton はここが真実**(以前は native product 内に隠れ ImportMap から見えなかった)—
    /// Dependency Visitor が Materials/Skeleton から ImportMap を機械生成し、cook が product へ焼く。
    /// </summary>
    // wire ID は native の kSkinnedMeshAssetTypeId('MSKN'。MeshCook/SkinnedMesh.h)と一致させる。
    [AssetType("Zen.SkinnedMesh")]
    public sealed class SkinnedMeshAsset : Asset
    {
        [Browsable(false)]
        [ZnProperty]
        public string Name { get; set; } = string.Empty;

        /// <summary>参照するアニメ骨格(SkinBinding の結合先)。cook が product の skeletonGuid へ焼く。</summary>
        [ZnProperty]
        public HardAssetId<SkeletonAsset> Skeleton { get; set; }

        /// <summary>永続マテリアル slot(<see cref="StaticMeshAsset.Materials"/> と同じ規則)。</summary>
        [ZnProperty]
        public List<StaticMaterialSlot> Materials { get; set; } = new();

        /// <summary>imported slot index → 永続 Materials index(<see cref="StaticMeshAsset.ImportedMaterialSlotMap"/> と同じ規則)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public List<uint> ImportedMaterialSlotMap { get; set; } = new();

        // 宣言的 bulk スロット(BulkNames "Geometry" で束縛)。LOD0(最詳細)。
        [Browsable(false)]
        [ZnProperty]
        public AssetBulkData? Geometry { get; set; }

        // 離散 LOD チェーン(LOD1..。個数任意。Docs/Design/SkinnedMeshLod.md)。
        // 可変個 bulk スロット: 要素ごとに "GeometryLods[NNN]"(0 詰め 3 桁)の bulk 行になり、
        // ordinal 順で Geometry(LOD0)が常に行 0 = native cook の bulk[0] 読みと互換。
        // 切替しきい値は cook が自動算出(将来ここに上書きを足す)。
        [Browsable(false)]
        [ZnProperty]
        public List<AssetBulkData> GeometryLods { get; set; } = new();

        /// <summary>LOD チェーン(LOD1..)の一括差し替え(null/空 = LOD なし)。</summary>
        /// <summary>要約(LOD0 + GeometryLods の順)。import 時に機械生成。bulk を開かずに読める。</summary>
        [Browsable(false)]
        [ZnProperty]
        public MeshSummary Summary { get; set; } = new();

        /// <summary>LOD0 bulk の ContentHash(小文字 hex)。空 = 旧アセット。</summary>
        [Browsable(false)]
        [ZnProperty]
        public string GeometryHash { get; set; } = string.Empty;

        public void SetGeometryLods(IReadOnlyList<AssetBulkData>? lods)
        {
            GeometryLods = lods != null ? new List<AssetBulkData>(lods) : new List<AssetBulkData>();
        }
    }

    /// <summary>
    /// アニメ骨格アセット(joint 木+bind pose。inverse bind はメッシュ側)。cook 不要
    /// (Fbx2Asset の出力 = product blob がそのままランタイム形式)。
    /// </summary>
    // wire ID = kSkeletonAssetTypeId('SKEL')。
    [AssetType("Zen.Skeleton")]
    public sealed class SkeletonAsset : Asset
    {
        [Browsable(false)]
        [ZnProperty]
        public string Name { get; set; } = string.Empty;

        // 宣言的 bulk スロット(BulkNames "Joints")。authoring artifact 'ZSKA'(joint 木+バインドポーズ+名前)。
        // cook(SkeletonCooker → MeshCookHost)がここから SkeletonProduct を生成する。
        [Browsable(false)]
        [ZnProperty]
        public AssetBulkData? Joints { get; set; }

        /// <summary>
        /// この骨格の見た目として使う SkinnedMesh(アニメプレビュー/AnimClip サムネイル)。
        /// <b>エディタ専用</b>(ランタイムは使わない)。取り込み時に同ソースの先頭 SkinnedMesh を
        /// 既定値として書き込み、ユーザーが差し替えられる。無効 = ボーン表示のみ。
        /// </summary>
        [ZnProperty(EditorOnly = true)]
        public HardAssetId<SkinnedMeshAsset> PreviewMesh { get; set; }
    }

    /// <summary>
    /// アニメクリップアセット(固定レートベイク済みトラック+ルートモーション)。cook 不要
    /// (Fbx2Asset の出力がそのままランタイム形式)。
    /// </summary>
    // wire ID = kAnimClipAssetTypeId('ANIM')。
    [AssetType("Zen.AnimClip")]
    public sealed class AnimClipAsset : Asset
    {
        [Browsable(false)]
        [ZnProperty]
        public string Name { get; set; } = string.Empty;

        // 宣言的 bulk スロット(BulkNames "Tracks")。authoring artifact 'ZANA' = シーンレートで一様に再サンプルした
        // 非圧縮の local TRS(per-axis スケール・ルートモーション未抽出)。cook(AnimClipCooker → MeshCookHost)が
        // ここから AnimClipProduct を生成する。将来の圧縮(ACL)はこの入力をそのまま使う。
        [Browsable(false)]
        [ZnProperty]
        public AssetBulkData? Tracks { get; set; }

        /// <summary>
        /// cook 設定: root joint の水平移動+ヨーを rootMotion へ分離する(in-place 化)。false = ポーズに残す。
        /// 水平移動もヨーも無いクリップは true でも rootMotion 空。
        /// </summary>
        [DisplayName("Extract Root Motion")]
        [Description("ルートの水平移動とヨーを rootMotion へ分離する(in-place 化)。オフ = ポーズに残す")]
        [ZnProperty]
        public bool ExtractRootMotion { get; set; } = true;

        /// <summary>
        /// このクリップが作られた骨格(取り込み時に確定する)。<b>エディタ専用</b> —
        /// ランタイムは骨格を mesh 側の skeletonGuid から解決し、クリップは joint の pathHash で
        /// 結合するので、実行に要らない(cook の閉包へ引きずらないため EditorOnly)。
        ///
        /// 用途はプレビューの既定骨格、取り込み時の包含検査、互換メッシュの逆引き。
        /// この参照があることで「同じ FBX 由来か」といった推測が不要になる。
        /// </summary>
        [Browsable(false)]
        [ZnProperty(EditorOnly = true)]
        public HardAssetId<SkeletonAsset> Skeleton { get; set; }
    }

    /// <summary>
    /// SkinnedMesh の cook を Zen-MeshCookHost.dll へ委譲するインプロセスクッカー
    /// (<see cref="StaticMeshCooker"/> と同形+Skeleton guid を渡す)。
    /// </summary>
    internal sealed class SkinnedMeshCooker : AssetCooker<SkinnedMeshAsset>
    {
        public SkinnedMeshCooker(IAssetTypeRegistry types) : base(types) { }

        public override string CacheStamp => EngineTools.ToolSourceStamp("Zen-MeshCookHost.dll");

        public override AssetCookResult Cook(SkinnedMeshAsset asset, AssetCookContext context)
        {
            if (!NativeMeshCook.IsAvailable(out string? error))
            {
                return AssetCookResult.Fail(error!);
            }
            if (!asset.Skeleton.Value.IsValid)
            {
                // Skeleton はオーサリングの必須参照(product へ焼く結合先)。無しは cook 不能=fail-loud。
                return AssetCookResult.Fail(
                    $"SkinnedMeshAsset '{context.AssetFilePath}' に Skeleton が設定されていません。");
            }
            byte[] materials = MeshCookInterop.GuidBytes(asset.Materials);
            uint[] slotMap = asset.ImportedMaterialSlotMap.ToArray();
            int code = NativeMeshCook.ZenCookSkinnedMesh(
                context.AssetFilePath, context.OutputPath,
                materials, asset.Materials.Count, slotMap, slotMap.Length,
                MeshCookInterop.GuidBytes(asset.Skeleton.Value));
            return code == 0
                ? AssetCookResult.Ok()
                : AssetCookResult.Fail(
                    $"ZenCookSkinnedMesh('{context.AssetFilePath}') failed ({MeshCookInterop.Describe(code)}).");
        }
    }
}
