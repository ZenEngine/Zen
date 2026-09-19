using System.Collections.Generic;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// スプラインの用途。C++ <c>zen::TerrainSplineKind</c> と値一致。
    /// Road / Water は距離場(DistanceRoad / DistanceWater)の入力にもなる。
    /// </summary>
    public enum TerrainSplineKind : byte
    {
        Generic = 0,
        Road = 1,
        Water = 2,
    }

    /// <summary>
    /// スプラインの制御点。位置/幅/法肩はテクセル単位、高さ/落ち込みは m
    /// (C++ <c>zen::TerrainSplinePoint</c> と 1:1)。
    /// </summary>
    public sealed class TerrainSplinePoint
    {
        [ZnProperty] public float X { get; set; }
        [ZnProperty] public float Z { get; set; }

        [ZnProperty] public float HalfWidth { get; set; } = 1.0f;

        /// <summary>この点での目標高さ(m)。</summary>
        [ZnProperty] public float Height { get; set; }

        /// <summary><see cref="HalfWidth"/> の外側の減衰帯(テクセル)。</summary>
        [ZnProperty] public float Shoulder { get; set; }

        /// <summary>法肩の外縁での高さ変化(m。負 = 下がる)。</summary>
        [ZnProperty] public float EmbankmentDrop { get; set; }
    }

    /// <summary>
    /// 折れ線のスプライン(道路/川/尾根)。パッチと同じく Paint 層と同じ表現へラスタライズされる
    /// (Docs/Design/ProceduralLandscape.md §3.1)。C++ <c>zen::TerrainSplineDesc</c> と 1:1。
    /// </summary>
    public sealed class TerrainSpline
    {
        [ZnProperty] public TerrainSplineKind Kind { get; set; } = TerrainSplineKind.Generic;

        [ZnProperty] public List<TerrainSplinePoint> Points { get; set; } = new();

        /// <summary>true = 始点と終点をつなぐ。</summary>
        [ZnProperty] public bool Closed { get; set; }

        [ZnProperty] public TerrainPatchBlend Blend { get; set; } = TerrainPatchBlend.Alpha;

        /// <summary>重なったときの適用順(大きいほど後勝ち)。</summary>
        [ZnProperty] public int Priority { get; set; }

        /// <summary>マテリアル ID。255(C++ の <c>kTerrainPatchNoMaterial</c>)= 変更しない。</summary>
        [ZnProperty] public int MaterialId { get; set; } = 255;
    }
}
