using System;
using System.Collections.Generic;
using System.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Placement.Reference;

namespace ZenEditor.Placement.Model
{
    /// <summary>
    /// 配置グラフのノード語彙(§5.3)。<c>PlacementGraphCompiler</c> が native の命令(PlacementOpCode)へ落とす。
    /// 入力ピン数とパラメータの意味は <see cref="PlacementGraphNode"/> 参照。
    /// </summary>
    public enum PlacementNodeKind : byte
    {
        WorldData = 0,      // 0 入力。P[0] = 層 index(PlacementWorldDataLayer)
        Range = 1,          // 1 入力。P[0] = lo, P[1] = hi, P[2] = falloff 幅(入力と同じ単位)
        Curve = 2,          // 1 入力。CurvePoints = (x, y) 対
        Noise = 3,          // 0 入力。P[0] = 周波数(1/m), P[1] = seed オフセット(整数)
        Distance = 4,       // 0 入力。P[0] = 距離層 index(DistanceWater/Road/Object)= WorldData と同じ命令
        ParentDistance = 5, // 0 入力
        Multiply = 6,       // 2 入力
        Add = 7,            // 2 入力
        Max = 8,            // 2 入力
        Min = 9,            // 2 入力
        Lerp = 10,          // 3 入力(a, b, t)
        Remap = 11,         // 1 入力。P[0..1] = 入力範囲, P[2..3] = 出力範囲
        Invert = 12,        // 1 入力
        BiomeWeight = 13,   // 0 入力
        Output = 14,        // 1 入力(viability)
        Const = 15,         // 0 入力。P[0] = 値
        Smoothstep = 16,    // 1 入力。P[0] = edge0, P[1] = edge1
        Threshold = 17,     // 1 入力。P[0] = しきい値
    }

    /// <summary>入力ピン → 供給ノード。</summary>
    public sealed class PlacementGraphLink
    {
        [ZnProperty] public int Pin { get; set; }
        [ZnProperty] public Guid Source { get; set; }
    }

    /// <summary>グラフの 1 ノード。パラメータは設計値(float。層 index/seed は整数値として格納)。</summary>
    public sealed class PlacementGraphNode
    {
        [ZnProperty] public Guid Id { get; set; } = Guid.NewGuid();
        [ZnProperty] public PlacementNodeKind Kind { get; set; } = PlacementNodeKind.Const;
        /// <summary>種類ごとのパラメータ(<see cref="PlacementNodeKind"/> の注記)。</summary>
        [ZnProperty] public List<float> Parameters { get; set; } = new();
        /// <summary>Curve の (x, y) 対の平坦列。</summary>
        [ZnProperty] public List<float> CurvePoints { get; set; } = new();
        /// <summary>入力ピン → 供給ノード id。</summary>
        [ZnProperty] public List<PlacementGraphLink> Inputs { get; set; } = new();
        /// <summary>
        /// WorldData ノードが読む**名前付き属性**(ProceduralLandscape.md §13.11。プロジェクトの属性表 = TerrainAttributes)。
        /// 空 = Parameters[0] の層 index をそのまま読む(派生層 Height/Slope/... と旧データ)。名前は cook / 表示のたびに
        /// 属性表でスロットへ解決する(表を並べ替えてもグラフは追従。無い名前はコンパイルエラー)。
        /// Vector2 属性の成分は Parameters[1](0 = x / 1 = y)。
        /// </summary>
        [ZnProperty] public string Attribute { get; set; } = string.Empty;
        [Browsable(false)] [ZnProperty] public double EditorX { get; set; }
        [Browsable(false)] [ZnProperty] public double EditorY { get; set; }

        /// <summary>種類ごとの入力ピン数。</summary>
        public static int InputCountOf(PlacementNodeKind kind) => kind switch
        {
            PlacementNodeKind.Multiply or PlacementNodeKind.Add or PlacementNodeKind.Max or PlacementNodeKind.Min => 2,
            PlacementNodeKind.Lerp => 3,
            PlacementNodeKind.Range or PlacementNodeKind.Curve or PlacementNodeKind.Remap or PlacementNodeKind.Invert
                or PlacementNodeKind.Output or PlacementNodeKind.Smoothstep or PlacementNodeKind.Threshold => 1,
            _ => 0,
        };

        public float Param(int index, float fallback = 0.0f) => index < Parameters.Count ? Parameters[index] : fallback;

        public Guid? SourceOf(int pin)
        {
            foreach (PlacementGraphLink link in Inputs)
            {
                if (link.Pin == pin) return link.Source;
            }
            return null;
        }
    }

    /// <summary>
    /// 配置グラフ(Docs/Design/ProceduralLandscape.md §5.3。'PLCG')。viability 式をノードで書く。
    /// cook = <c>PlacementGraphCompiler</c> が DAG を native 命令列(レジスタ ≤ 16)へ平坦化する。
    /// </summary>
    [AssetType("Zen.PlacementGraph")]
    public sealed partial class PlacementGraphAsset : Asset
    {
        [DisplayName("Nodes")]
        [ZnProperty]
        public List<PlacementGraphNode> Nodes { get; set; } = new();

        public PlacementGraphNode? FindNode(Guid id)
        {
            foreach (PlacementGraphNode node in Nodes)
            {
                if (node.Id == id) return node;
            }
            return null;
        }
    }
}
