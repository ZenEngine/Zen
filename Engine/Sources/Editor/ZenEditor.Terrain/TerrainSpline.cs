using System;
using System.Collections.Generic;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// スプラインの用途。C++ <c>zen::TerrainSplineKind</c>(TerrainSplineComponent.h)と値一致(River = Water)。
    /// Road / Water は距離場(DistanceRoad / DistanceWater)の入力にもなる。
    /// </summary>
    public enum TerrainSplineKind : byte
    {
        Generic = 0,
        Road = 1,
        Water = 2,
    }

    /// <summary>
    /// スプラインの制御点。位置/幅/法肩は m(地形原点基準。cooker が 0.5 m 格子のテクセルへ換算する)、
    /// 高さ/落ち込みは m(高さ場の値 = ワールド Y − 地形 Entity の平行移動 − OriginY)。
    /// C++ <c>zen::TerrainSplinePoint</c> と 1:1(cooker main.cpp が換算)。
    /// </summary>
    public sealed class TerrainSplinePoint
    {
        [ZnProperty] public float X { get; set; }
        [ZnProperty] public float Z { get; set; }

        [ZnProperty] public float HalfWidth { get; set; } = 1.0f;

        /// <summary>この点での目標高さ(m)。</summary>
        [ZnProperty] public float Height { get; set; }

        /// <summary><see cref="HalfWidth"/> の外側の減衰帯(m)。</summary>
        [ZnProperty] public float Shoulder { get; set; }

        /// <summary>法肩の外縁での高さ変化(m。負 = 下がる)。</summary>
        [ZnProperty] public float EmbankmentDrop { get; set; }

        public TerrainSplinePoint Clone() => (TerrainSplinePoint)MemberwiseClone();
    }

    /// <summary>
    /// 折れ線のスプライン(道路/川/尾根)。パッチと同じく Paint 層と同じ表現へラスタライズされる
    /// (Docs/Design/ProceduralLandscape.md §3.1)。C++ <c>zen::TerrainSplineDesc</c> と 1:1。
    /// レベルの <c>TerrainSplineComponent</c> から生成される要素は <see cref="Tag"/> が
    /// <see cref="ComponentTagPrefix"/> で始まる(§13.2。エディタが作り直す。手で足したものは残る)。
    /// </summary>
    public sealed class TerrainSpline
    {
        /// <summary>レベルの TerrainSplineComponent から生成された要素の <see cref="Tag"/> 接頭辞("spline:&lt;entity&gt;/&lt;component&gt;")。</summary>
        public const string ComponentTagPrefix = "spline:";

        [ZnProperty] public TerrainSplineKind Kind { get; set; } = TerrainSplineKind.Generic;

        [ZnProperty] public List<TerrainSplinePoint> Points { get; set; } = new();

        /// <summary>true = 始点と終点をつなぐ。</summary>
        [ZnProperty] public bool Closed { get; set; }

        [ZnProperty] public TerrainPatchBlend Blend { get; set; } = TerrainPatchBlend.Alpha;

        /// <summary>重なったときの適用順(大きいほど後勝ち)。</summary>
        [ZnProperty] public int Priority { get; set; }

        /// <summary>マテリアル ID。255(C++ の <c>kTerrainPatchNoMaterial</c>)= 変更しない。</summary>
        [ZnProperty] public int MaterialId { get; set; } = 255;

        /// <summary>
        /// 描く先の Splines 編集層(<see cref="TerrainEditLayer.Id"/>)。Guid.Empty = 全ての Splines 層(旧データ互換)。
        /// 種類ごとに層を分ける(Decima の Road Layer / River Layer)ための束縛。
        /// </summary>
        [ZnProperty] public Guid LayerId { get; set; }

        /// <summary>任意の目印。レベルのコンポーネント由来は <see cref="ComponentTagPrefix"/> で始まる。</summary>
        [ZnProperty] public string Tag { get; set; } = string.Empty;

        /// <summary>
        /// true = 各点の <see cref="TerrainSplinePoint.Height"/> は「その場所の下位層の高さ + Height(オフセット)」として
        /// cooker が解決する(地形に沿う道・地形から掘る川)。false = Height が目標高さ(m)そのもの。
        /// </summary>
        [ZnProperty] public bool FollowTerrain { get; set; }

        /// <summary>レベルの TerrainSplineComponent から生成された要素か(<see cref="Tag"/> から判定)。</summary>
        public bool IsComponentGenerated =>
            Tag != null && Tag.StartsWith(ComponentTagPrefix, StringComparison.Ordinal);

        /// <summary>深いコピー(点列も複製)。ライブ反映の「ランタイムが今表示している生成物」の控えに使う(§13.10)。</summary>
        public TerrainSpline Clone()
        {
            var copy = (TerrainSpline)MemberwiseClone();
            copy.Points = new List<TerrainSplinePoint>(Points.Count);
            foreach (TerrainSplinePoint p in Points)
            {
                copy.Points.Add(p.Clone());
            }
            return copy;
        }

        /// <summary>リストの深いコピー。</summary>
        public static List<TerrainSpline> CloneList(IEnumerable<TerrainSpline> splines)
        {
            var list = new List<TerrainSpline>();
            foreach (TerrainSpline s in splines)
            {
                list.Add(s.Clone());
            }
            return list;
        }
    }
}
