using System;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 編集層の種類。C++ <c>zen::TerrainEditLayerKind</c>(EditLayerCompose.h)と値一致。
    /// **Paint 以外はブラシで描けない**(生成物 = 再生成で上書きされる)。
    /// </summary>
    public enum TerrainEditLayerKind : byte
    {
        /// <summary>ブラシで書く唯一の層。</summary>
        Paint = 0,

        /// <summary>スプラインから生成(手描き不可)。</summary>
        Splines = 1,

        /// <summary>パッチから生成(手描き不可)。</summary>
        Patches = 2,

        /// <summary>侵食/外部ツールが書く(手描き不可)。</summary>
        Procedural = 3,
    }

    /// <summary>
    /// 地形の編集層 1 枚(Docs/Design/ProceduralLandscape.md §4)。高さ差分/マテリアル ID/重みの 3 つの
    /// bulk が <see cref="TerrainAsset.EditLayerHeightDeltas"/> 等に**同じ添字**で並ぶ。
    /// 既定値は C++ の <c>TerrainEditLayerInput</c>(EditLayerCompose.h)と一致させること。
    /// </summary>
    public sealed class TerrainEditLayer
    {
        /// <summary>層の安定 id(並べ替え/Undo で添字が動くため)。</summary>
        [ZnProperty] public Guid Id { get; set; } = Guid.NewGuid();

        [ZnProperty] public string Name { get; set; } = string.Empty;

        [ZnProperty] public TerrainEditLayerKind Kind { get; set; } = TerrainEditLayerKind.Paint;

        /// <summary>false = 合成に寄与しない。</summary>
        [ZnProperty] public bool Visible { get; set; } = true;

        /// <summary>true = 手で編集できない(生成層)。</summary>
        [ZnProperty] public bool Locked { get; set; }

        /// <summary>高さ差分の寄与率(−1..1)。</summary>
        [ZnProperty] public float HeightAlpha { get; set; } = 1.0f;

        /// <summary>マテリアル重みの寄与率(0..1)。</summary>
        [ZnProperty] public float WeightAlpha { get; set; } = 1.0f;

        /// <summary>
        /// マテリアルのスタックでの表示(§13.20)。false = この層のマテリアルの寄与だけを外す(高さは <see cref="Visible"/> のまま)。
        /// 層全体を消すのは <see cref="Visible"/>(高さもマテリアルも)。
        /// </summary>
        [ZnProperty] public bool MaterialVisible { get; set; } = true;

        /// <summary>int16 1 単位 = 何 m か(既定 1 cm = ±327 m)。</summary>
        [ZnProperty] public float HeightUnit { get; set; } = 0.01f;
    }
}
