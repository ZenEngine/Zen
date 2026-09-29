using System;
using System.Collections.Generic;
using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>高さソースのコンテナ形式(デコードは cook 側 native = Zen-TerrainCooker)。</summary>
    public enum TerrainSourceFormat : byte
    {
        Exr = 0,   // OpenEXR(R = 高さ)。Houdini/Gaea の float 出力
        R16 = 1,   // ヘッダ無し LE u16 行優先(UE/Unity 互換の raw。SourceWidth/SourceHeight 必須)
        Png16 = 2, // PNG(16bit グレー推奨。8bit も可)
    }

    /// <summary>地表マテリアル層(≤16)。テクスチャ参照は ImportMap の Hard 参照として機械生成される。</summary>
    public sealed class TerrainLayer
    {
        [ZnProperty] public HardAssetId<Texture2DAsset> Albedo { get; set; }
        [ZnProperty] public HardAssetId<Texture2DAsset> Normal { get; set; }
        /// <summary>AO/Roughness/Metallic パック(A = 高さブレンド用の高さ)。</summary>
        [ZnProperty] public HardAssetId<Texture2DAsset> Arm { get; set; }
        [ZnProperty] public float TilingMeters { get; set; } = 4.0f;
        [ZnProperty] public float HeightBlendSharpness { get; set; } = 0.2f;
        /// <summary>被覆ルール(TerrainSurfaceComposite.md §2.3)。傾斜 [Start, End] 度の範囲でこの層を自動的に重ねる。</summary>
        [ZnProperty] public float CoverageSlopeStartDeg { get; set; } = 0.0f;
        [ZnProperty] public float CoverageSlopeEndDeg { get; set; } = 90.0f;
        /// <summary>高度 [Start, End] m の範囲(Start == End は高度条件なし)。</summary>
        [ZnProperty] public float CoverageHeightStart { get; set; } = 0.0f;
        [ZnProperty] public float CoverageHeightEnd { get; set; } = 0.0f;
        /// <summary>手塗り ID に対する強さ(0 = 無効。既定)。</summary>
        [ZnProperty] public float CoverageStrength { get; set; } = 0.0f;
    }

    /// <summary>
    /// 地形のオーサリングアセット。**Create → Terrain で空のまま作り、エディタ(または <c>zen terrain.import-heightmap</c>)で
    /// ハイトマップ/マテリアル ID マップを取り込む**(UE Landscape の Import Heightmap と同じ順序。ファイルドロップの
    /// importer は持たない=通常のテクスチャ設定と混ざらない)。ソースは高さ場の**元ファイルそのもの**(bulk[0])と
    /// 任意のマテリアル ID PNG(bulk[1])。セクタ分割(128m / 257²)・quadtree 間引き・R16 量子化は cook 側 native。
    /// 高さの実値 = HeightOffset + v * HeightScale(EXR は v=R そのまま、R16/PNG は v=u16/65535)。
    /// </summary>
    [AssetType("Zen.Terrain")]
    public sealed partial class TerrainAsset : Asset
    {
        [Browsable(false)]
        [ZnProperty]
        public TerrainSourceFormat SourceFormat { get; set; } = TerrainSourceFormat.R16;

        /// <summary>ソース画像の寸法(取り込み時に確定。R16 は必須、EXR/PNG は 0 = cook がヘッダから決める)。</summary>
        [DisplayName("Source Width")]
        [ReadOnly(true)]
        [ZnProperty]
        public int SourceWidth { get; set; }

        [DisplayName("Source Height")]
        [ReadOnly(true)]
        [ZnProperty]
        public int SourceHeight { get; set; }

        /// <summary>LOD0 セクタ(128m)の個数。0 = 自動(cook がソース寸法から ceil((n-1)/256))。</summary>
        [DisplayName("Sectors X")]
        [Description("0 = ソース寸法から自動")]
        [ZnProperty]
        public int SectorsX { get; set; }

        [DisplayName("Sectors Z")]
        [Description("0 = ソース寸法から自動")]
        [ZnProperty]
        public int SectorsZ { get; set; }

        /// <summary>高さの倍率(m)。R16/PNG は 0..1 → 0..HeightScale、EXR は R × HeightScale。</summary>
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Height Scale")]
        public partial float HeightScale { get; set; } = 100.0f;

        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Height Offset")]
        public partial float HeightOffset { get; set; }

        /// <summary>ワールド原点(LOD0 セクタ (0,0) の (-x,-z) 角)。</summary>
        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Origin X")]
        public partial float OriginX { get; set; }

        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Origin Y")]
        public partial float OriginY { get; set; }

        [ObservableProperty]
        [ZnProperty]
        [DisplayName("Origin Z")]
        public partial float OriginZ { get; set; }

        /// <summary>地表マテリアル層(index = MaterialID)。空 = 層 0 の定数色。</summary>
        [DisplayName("Layers")]
        [ZnProperty]
        public List<TerrainLayer> Layers { get; set; } = new();

        /// <summary>
        /// パッチ層(Docs/Design/ProceduralLandscape.md §3.1)。手で置いたものと、手続き配置のベイクが
        /// 生成したもの(<see cref="TerrainPatch.IsPlacementGenerated"/>)が混在する。
        /// </summary>
        [DisplayName("Patches")]
        [ZnProperty]
        public List<TerrainPatch> Patches { get; set; } = new();

        /// <summary>高さソースの元ファイル(bulk[0])。C# は不透明に運ぶだけ。null = 未取り込み(cook 不可)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public AssetBulkData? SourceFile { get; set; }

        /// <summary>マテリアル ID マップ(bulk[1] = PNG 8/16bit グレー、ソースと同寸)。null = 全 0。</summary>
        [Browsable(false)]
        [ZnProperty]
        public AssetBulkData? MaterialIdFile { get; set; }

        /// <summary>取り込み元のファイル名(表示用。再取り込みの手掛かり)。</summary>
        [DisplayName("Heightmap Source")]
        [ReadOnly(true)]
        [ZnProperty]
        public string SourceFileName { get; set; } = string.Empty;

        [DisplayName("Material ID Source")]
        [ReadOnly(true)]
        [ZnProperty]
        public string MaterialIdFileName { get; set; } = string.Empty;

        /// <summary>
        /// マテリアルのスタックの土台(取り込んだ ID マップ)を合成に入れるか(§13.20)。false = 取り込み無しと同じ(全 0 から)。
        /// 各編集層のマテリアルの寄与は <see cref="TerrainEditLayer.MaterialVisible"/>。
        /// </summary>
        [Browsable(false)]
        [ZnProperty]
        public bool MaterialBaseVisible { get; set; } = true;

        /// <summary>ハイトマップ取り込み済みか(cook の前提)。</summary>
        [Browsable(false)]
        public bool HasHeightmap => SourceFile != null;

        //--- 編集層(Docs/Design/ProceduralLandscape.md §4)------------------------------------
        // 層の並びと 3 つの bulk 配列は**同じ添字**で対応する(EditLayers[i] ↔ EditLayerHeightDeltas[i] …)。
        // 合成規則の正本は C++ の EditLayerCompose.h(既定値もそちらに合わせること)。

        /// <summary>編集層(下から順に合成)。</summary>
        [DisplayName("Edit Layers")]
        [ZnProperty]
        public List<TerrainEditLayer> EditLayers { get; set; } = new();

        /// <summary>層ごとの高さ差分(int16 行優先。単位は <see cref="TerrainEditLayer.HeightUnit"/>)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public List<AssetBulkData> EditLayerHeightDeltas { get; set; } = new();

        /// <summary>層ごとのマテリアル ID(u8 行優先)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public List<AssetBulkData> EditLayerMaterialIds { get; set; } = new();

        /// <summary>層ごとのマテリアル重み(u8 行優先。重み × alpha が 128 以上で ID 置換)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public List<AssetBulkData> EditLayerMaterialWeights { get; set; } = new();

        //--- スプライン(§3.1)----------------------------------------------------------------

        /// <summary>スプライン層(道路/川/尾根)。Road/Water は距離場の入力にもなる。</summary>
        [DisplayName("Splines")]
        [ZnProperty]
        public List<TerrainSpline> Splines { get; set; } = new();

        //--- 有限範囲層のパラメータ(§3 L6)。既定値は Tools/TerrainCooker と一致 ---------------

        [DisplayName("Sea Level Enabled")]
        [ZnProperty]
        public bool SeaLevelEnabled { get; set; }

        [DisplayName("Sea Level")]
        [ZnProperty]
        public float SeaLevel { get; set; }

        [DisplayName("Occlusion Directions")]
        [ZnProperty]
        public int OcclusionDirections { get; set; } = 8;

        [DisplayName("Occlusion Scan Range")]
        [ZnProperty]
        public float OcclusionScanRange { get; set; } = 32.0f;

        [DisplayName("Road Distance Range")]
        [ZnProperty]
        public float RoadDistanceRange { get; set; } = 64.0f;

        [DisplayName("Water Distance Range")]
        [ZnProperty]
        public float WaterDistanceRange { get; set; } = 64.0f;

        //--- 地形解析層 Relief / SunExposure(§13.19)。既定値は TerrainCookHost と一致 -------------

        /// <summary>Relief(起伏 = 高さ − 周りの平均)で比べる範囲の半径(m)。大きいほど大きな地形(山・谷)を見る。</summary>
        [DisplayName("Relief Radius")]
        [Description("起伏(周りより高いか低いか)を比べる範囲の半径(m)。大きいほど大きな地形を見る")]
        [ZnProperty]
        public float ReliefRadius { get; set; } = 32.0f;

        /// <summary>Relief の量子化の幅(m)。この高さの差で最大 / 最小に飽和する。</summary>
        [DisplayName("Relief Range")]
        [Description("起伏の値が最大 / 最小になる高さの差(m)。0.5 = 周りの平均と同じ高さ")]
        [ZnProperty]
        public float ReliefRange { get; set; } = 8.0f;

        /// <summary>SunExposure(日当たり)の正午の太陽の方位(度。+X = 0、+Z へ正回転)。</summary>
        [DisplayName("Sun Noon Azimuth")]
        [Description("日当たりの計算で使う正午の太陽の方位(度。+X = 0、+Z へ回る)。既定 −90 = 太陽は −Z 側")]
        [ZnProperty]
        public float SunNoonAzimuth { get; set; } = -90.0f;

        /// <summary>SunExposure の正午の太陽の仰角(度)。低いほど斜面の向きの差と影が強く出る。</summary>
        [DisplayName("Sun Noon Elevation")]
        [Description("正午の太陽の高さ(度)。低いほど斜面の向きと日陰の差が大きく出る")]
        [ZnProperty]
        public float SunNoonElevation { get; set; } = 60.0f;

        /// <summary>日の出〜日の入りを何個の太陽で平均するか。</summary>
        [DisplayName("Sun Samples")]
        [ZnProperty]
        public int SunSamples { get; set; } = 8;

        /// <summary>日陰を探す距離(m)。</summary>
        [DisplayName("Sun Scan Range")]
        [Description("日陰を作る地形を探す距離(m)")]
        [ZnProperty]
        public float SunScanRange { get; set; } = 64.0f;

        //--- WorldData のペイント層 / バイオーム / 配置の占有(§3 L6・L7)-----------------------

        /// <summary>ペイント層の枚数(product の paint0..3 に対応)。</summary>
        public const int WorldDataPaintCount = 4;

        /// <summary>
        /// ペイントスロット <paramref name="index"/> の表示名(スロットを占める Field の名前)。スロットは Field の格納先で、
        /// 割り当ては <see cref="Terrain.TerrainFieldPlan"/> が決める(Docs/Design/TerrainFields.md §2)。
        /// </summary>
        public static string WorldDataPaintName(int index) => Terrain.TerrainAttributes.Current.SlotDisplayName(index);

        //--- Field のスタック(Docs/Design/TerrainFields.md §3)-------------------------------------
        // 行の並びと 2 つの bulk 配列は**同じ添字**(FieldRows[i] ↔ FieldRowTargets[i] / FieldRowStrengths[i])。
        // 同じ FieldId の行どうしの並び = 合成順(先 = 下)。手描きの行だけが bulk を持つ(他は null)。

        /// <summary>全 Field のスタックの行。</summary>
        [Browsable(false)]
        [ZnProperty]
        public List<TerrainFieldRow> FieldRows { get; set; } = new();

        /// <summary>手描きの行の目標値(u8。成分ごとの面を続けて持つ = w×h × 成分数。Vector2 = 2 面)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public List<AssetBulkData> FieldRowTargets { get; set; } = new();

        /// <summary>手描きの行の強さ(u8 w×h。0 = 描いていない)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public List<AssetBulkData> FieldRowStrengths { get; set; } = new();

        /// <summary>バイオーム ID(u8 行優先)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public AssetBulkData? BiomeIds { get; set; }

        /// <summary>バイオーム重み(u8 行優先)。</summary>
        [Browsable(false)]
        [ZnProperty]
        public AssetBulkData? BiomeWeights { get; set; }

        /// <summary>焼き込み配置が書く占有マップ(1 m 格子 u8)。DistanceObject の入力。</summary>
        [Browsable(false)]
        [ZnProperty]
        public AssetBulkData? PlacementOccupancy { get; set; }

        //--- 編集層の増減(3 つの bulk 配列と添字を揃えて操作する)-----------------------------

        /// <summary>ブラシで描ける層を足す。</summary>
        public TerrainEditLayer? AddPaintLayer(string name) =>
            AddLayer(TerrainEditLayerKind.Paint, name, locked: false);

        /// <summary>スプライン/パッチから**生成**される層を足す(手描き不可)。</summary>
        public TerrainEditLayer? AddGeneratedLayer(TerrainEditLayerKind kind, string name) =>
            AddLayer(kind, name, locked: true);

        /// <summary>侵食/外部ツールが書く層を足す(手描き不可)。</summary>
        public TerrainEditLayer? AddProceduralLayer(string name) =>
            AddLayer(TerrainEditLayerKind.Procedural, name, locked: true);

        private TerrainEditLayer? AddLayer(TerrainEditLayerKind kind, string name, bool locked)
        {
            var layer = new TerrainEditLayer { Name = name, Kind = kind, Locked = locked };
            EditLayers.Add(layer);
            // bulk は遅延(書かれるまで null 相当)。添字だけ先に揃える。
            EditLayerHeightDeltas.Add(null!);
            EditLayerMaterialIds.Add(null!);
            EditLayerMaterialWeights.Add(null!);
            return layer;
        }

        /// <summary>外した層 1 枚(層 + 同じ添字の 3 つの bulk)。<see cref="InsertEditLayer"/> で同じ位置へ戻せる(Undo)。</summary>
        public sealed record RemovedEditLayer(int Index, TerrainEditLayer Layer,
            AssetBulkData? HeightDelta, AssetBulkData? MaterialIds, AssetBulkData? MaterialWeights);

        /// <summary>層を外し、戻すための情報を返す(範囲外は null)。</summary>
        public RemovedEditLayer? TakeEditLayer(int index)
        {
            if (index < 0 || index >= EditLayers.Count)
            {
                return null;
            }
            var removed = new RemovedEditLayer(index, EditLayers[index],
                ElementOrNull(EditLayerHeightDeltas, index), ElementOrNull(EditLayerMaterialIds, index),
                ElementOrNull(EditLayerMaterialWeights, index));
            RemoveEditLayer(index);
            return removed;
        }

        /// <summary><see cref="TakeEditLayer"/> で外した層を元の位置へ戻す(3 つの bulk 配列も同じ添字へ)。</summary>
        public void InsertEditLayer(RemovedEditLayer removed)
        {
            int index = System.Math.Clamp(removed.Index, 0, EditLayers.Count);
            EditLayers.Insert(index, removed.Layer);
            InsertPadded(EditLayerHeightDeltas, index, removed.HeightDelta);
            InsertPadded(EditLayerMaterialIds, index, removed.MaterialIds);
            InsertPadded(EditLayerMaterialWeights, index, removed.MaterialWeights);
        }

        /// <summary>3 つの bulk 配列を層の数まで null で埋める(遅延確保の配列へ添字で書く前に呼ぶ)。</summary>
        public void EnsureEditLayerBulkSlots()
        {
            PadTo(EditLayerHeightDeltas, EditLayers.Count);
            PadTo(EditLayerMaterialIds, EditLayers.Count);
            PadTo(EditLayerMaterialWeights, EditLayers.Count);
        }

        private static void PadTo(List<AssetBulkData> list, int count)
        {
            while (list.Count < count)
            {
                list.Add(null!);
            }
        }

        private static AssetBulkData? ElementOrNull(List<AssetBulkData> list, int index) =>
            index < list.Count ? list[index] : null;

        /** bulk 配列は層より短いことがある(遅延確保)。足りない分を null で埋めてから差し込む。 */
        private static void InsertPadded(List<AssetBulkData> list, int index, AssetBulkData? value)
        {
            while (list.Count < index)
            {
                list.Add(null!);
            }
            list.Insert(index, value!);
        }

        /// <summary>層と、それに対応する 3 つの bulk を同時に外す。</summary>
        public void RemoveEditLayer(int index)
        {
            if (index < 0 || index >= EditLayers.Count)
            {
                return;
            }
            EditLayers.RemoveAt(index);
            RemoveAtIfPresent(EditLayerHeightDeltas, index);
            RemoveAtIfPresent(EditLayerMaterialIds, index);
            RemoveAtIfPresent(EditLayerMaterialWeights, index);
        }

        private static void RemoveAtIfPresent(List<AssetBulkData> list, int index)
        {
            if (index < list.Count)
            {
                list.RemoveAt(index);
            }
        }

        /// <summary>Field <paramref name="fieldId"/> の行の添字(下から順)。</summary>
        public List<int> FieldRowIndices(Guid fieldId)
        {
            var list = new List<int>();
            for (int i = 0; i < FieldRows.Count; i++)
            {
                if (FieldRows[i].FieldId == fieldId)
                {
                    list.Add(i);
                }
            }
            return list;
        }

        /// <summary>行を <paramref name="index"/>(FieldRows の添字。範囲外 = 末尾)へ差し込む。bulk の添字も揃える。</summary>
        public void InsertFieldRow(int index, TerrainFieldRow row, AssetBulkData? target = null, AssetBulkData? strength = null)
        {
            index = index < 0 || index > FieldRows.Count ? FieldRows.Count : index;
            PadTo(FieldRowTargets, FieldRows.Count);
            PadTo(FieldRowStrengths, FieldRows.Count);
            FieldRows.Insert(index, row);
            FieldRowTargets.Insert(index, target!);
            FieldRowStrengths.Insert(index, strength!);
        }

        /// <summary>外した行(行 + 同じ添字の bulk)。<see cref="InsertFieldRow"/> で同じ位置へ戻せる(Undo)。</summary>
        public sealed record RemovedFieldRow(int Index, TerrainFieldRow Row, AssetBulkData? Target, AssetBulkData? Strength);

        public RemovedFieldRow? TakeFieldRow(int index)
        {
            if (index < 0 || index >= FieldRows.Count)
            {
                return null;
            }
            var removed = new RemovedFieldRow(index, FieldRows[index], ElementOrNull(FieldRowTargets, index), ElementOrNull(FieldRowStrengths, index));
            FieldRows.RemoveAt(index);
            RemoveAtIfPresent(FieldRowTargets, index);
            RemoveAtIfPresent(FieldRowStrengths, index);
            return removed;
        }

        public int IndexOfFieldRow(Guid rowId) => FieldRows.FindIndex(r => r.Id == rowId);

        /// <summary>手描きの行の bulk(無ければ null)。</summary>
        public (AssetBulkData? Target, AssetBulkData? Strength) FieldRowBulks(int index) =>
            (ElementOrNull(FieldRowTargets, index), ElementOrNull(FieldRowStrengths, index));

        /// <summary>手描きの行の bulk を差し替える(添字は揃えたまま)。</summary>
        public void SetFieldRowBulks(int index, AssetBulkData? target, AssetBulkData? strength)
        {
            PadTo(FieldRowTargets, FieldRows.Count);
            PadTo(FieldRowStrengths, FieldRows.Count);
            FieldRowTargets[index] = target!;
            FieldRowStrengths[index] = strength!;
        }
    }
}
