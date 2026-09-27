using System;
using System.Collections.Generic;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>パッチの形。C++ <c>zen::TerrainPatchShape</c> と値一致(wire = u8)。</summary>
    public enum TerrainPatchShape : byte
    {
        /// <summary>楕円(HalfSizeX × HalfSizeZ)。</summary>
        Circle = 0,

        /// <summary>角丸矩形(<see cref="TerrainPatch.CornerRadius"/>)。</summary>
        RoundedRect = 1,
    }

    /// <summary>高さ/重みの合成方法。C++ <c>zen::TerrainPatchBlend</c> と値一致(wire = u8)。</summary>
    public enum TerrainPatchBlend : byte
    {
        /// <summary><see cref="TerrainPatch.HeightValue"/> を目標高さとして被覆率でブレンドする。</summary>
        Alpha = 0,

        /// <summary><see cref="TerrainPatch.HeightValue"/> を差分(m)として加算する。</summary>
        Additive = 1,

        /// <summary>目標高さとの min。</summary>
        Min = 2,

        /// <summary>目標高さとの max。</summary>
        Max = 3,
    }

    /// <summary>
    /// 地形のパッチ 1 個(Docs/Design/ProceduralLandscape.md §3.1 Patch/Spline)。
    /// 寸法はテクセル単位、高さは m。ラスタライズは C++(<c>TerrainPatchDesc</c> と 1:1 対応)。
    /// </summary>
    public sealed class TerrainPatch
    {
        /// <summary>
        /// 手続き配置のベイクが生成したパッチに付く <see cref="Tag"/> の接頭辞。
        /// 再ベイク時に「前回の生成分だけ」を差し替えるための目印(手で置いたパッチは残す)。
        /// </summary>
        public const string PlacementTagPrefix = "placement:";

        /// <summary>レベルの TerrainPatchComponent(地形ボリューム §13.15)から生成された要素の <see cref="Tag"/> 接頭辞。</summary>
        public const string ComponentTagPrefix = "patch:";

        [ZnProperty] public TerrainPatchShape Shape { get; set; } = TerrainPatchShape.Circle;

        [ZnProperty] public float CenterX { get; set; }
        [ZnProperty] public float CenterZ { get; set; }

        [ZnProperty] public float HalfSizeX { get; set; } = 1.0f;
        [ZnProperty] public float HalfSizeZ { get; set; } = 1.0f;

        /// <summary>ローカル軸を +Y 周りに回す(XZ 平面。正 = X→Z 向き)。</summary>
        [ZnProperty] public float RotationDeg { get; set; }

        /// <summary><see cref="TerrainPatchShape.RoundedRect"/> の角半径(テクセル)。</summary>
        [ZnProperty] public float CornerRadius { get; set; }

        /// <summary>0..1(半サイズに対する外縁の減衰帯の比率)。</summary>
        [ZnProperty] public float Falloff { get; set; }

        [ZnProperty] public TerrainPatchBlend Blend { get; set; } = TerrainPatchBlend.Alpha;

        /// <summary>重なったパッチの適用順(大きいほど後勝ち)。</summary>
        [ZnProperty] public int Priority { get; set; }

        /// <summary>Alpha/Min/Max = 目標高さ(m)、Additive = 差分(m)。</summary>
        [ZnProperty] public float HeightValue { get; set; }

        /// <summary>マテリアル ID。255(C++ の <c>kTerrainPatchNoMaterial</c>)= 変更しない。</summary>
        [ZnProperty] public int MaterialId { get; set; } = 255;

        /// <summary>0..1(マテリアル重みの倍率)。</summary>
        [ZnProperty] public float WeightScale { get; set; } = 1.0f;

        /// <summary>任意の目印。手続き配置の生成分は <see cref="PlacementTagPrefix"/> で始まる。</summary>
        [ZnProperty] public string Tag { get; set; } = string.Empty;

        // ---- 属性ペイント(ProceduralLandscape.md §13.15 地形ボリューム)----
        /// <summary>塗る WorldData Paint スロット(0..3)。-1 = 塗らない。</summary>
        [ZnProperty] public int PaintSlot { get; set; } = -1;
        /// <summary>塗る値(0..255)。</summary>
        [ZnProperty] public int PaintValue { get; set; }
        /// <summary>塗り方(Alpha = 値へ被覆率で寄せる / Additive = 足す / Min・Max = 片方向)。</summary>
        [ZnProperty] public TerrainPatchBlend PaintBlend { get; set; } = TerrainPatchBlend.Alpha;

        /// <summary>手続き配置のベイクが生成したパッチか(<see cref="Tag"/> から判定)。</summary>
        public bool IsPlacementGenerated =>
            Tag != null && Tag.StartsWith(PlacementTagPrefix, StringComparison.Ordinal);

        /// <summary>レベルの TerrainPatchComponent 由来か。</summary>
        public bool IsComponentGenerated =>
            Tag != null && Tag.StartsWith(ComponentTagPrefix, StringComparison.Ordinal);

        public TerrainPatch Clone() => (TerrainPatch)MemberwiseClone();

        public static List<TerrainPatch> CloneList(IReadOnlyList<TerrainPatch> patches)
        {
            var list = new List<TerrainPatch>(patches.Count);
            foreach (TerrainPatch p in patches)
            {
                list.Add(p.Clone());
            }
            return list;
        }
    }
}
