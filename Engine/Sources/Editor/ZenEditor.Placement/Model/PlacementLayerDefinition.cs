using System;
using System.Collections.Generic;
using System.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Placement.Reference;

namespace ZenEditor.Placement.Model
{
    /// <summary>焼き(Baked)か実行時生成(Runtime)か(§5.2 tier)。wire 値は native PlacementTier。</summary>
    public enum PlacementTier : byte { Baked = 0, Runtime = 1 }

    /// <summary>焼き時の交差判定形状(native PlacementColliderShape)。</summary>
    public enum PlacementColliderShape : byte { Sphere = 0, Capsule = 1, Box = 2 }

    /// <summary>ヨーの決め方(native PlacementYawMode)。</summary>
    public enum PlacementYawMode : byte { Random = 0, Slope = 1, Wind = 2 }

    /// <summary>実行時の衝突体(native PlacementCollision)。</summary>
    public enum PlacementCollision : byte { None = 0, Static = 1, Entity = 2 }

    /// <summary>種(メッシュ)。<see cref="Weight"/> = 選択重み(相対)。</summary>
    public sealed class PlacementSpeciesDefinition
    {
        [ZnProperty] public HardAssetId<StaticMeshAsset> Mesh { get; set; }
        [ZnProperty] public float Weight { get; set; } = 1.0f;
        [ZnProperty] public PlacementColliderShape Collider { get; set; } = PlacementColliderShape.Sphere;
        /// <summary>m(XZ 半径。Box は半幅の最大)。</summary>
        [ZnProperty] public float ColliderRadius { get; set; } = 1.0f;
        /// <summary>m(Capsule/Box の半高。Sphere は radius)。</summary>
        [ZnProperty] public float ColliderHalfHeight { get; set; } = 1.0f;
        /// <summary>viability 0..1 → スケール [Min, Max](線形ランプ)。</summary>
        [ZnProperty] public float SizeByViabilityMin { get; set; } = 1.0f;
        [ZnProperty] public float SizeByViabilityMax { get; set; } = 1.0f;
    }

    /// <summary>配置規則(§5.2 placeRules)。</summary>
    public sealed class PlacementRulesDefinition
    {
        /// <summary>法線への追従(0..1)。</summary>
        [ZnProperty] public float AlignToNormal { get; set; }
        [ZnProperty] public PlacementYawMode Yaw { get; set; } = PlacementYawMode.Random;
        [ZnProperty] public PlacementCollision Collision { get; set; } = PlacementCollision.None;
        /// <summary>再試行回数(1..8)。</summary>
        [ZnProperty] public int Attempts { get; set; } = 1;
        [ZnProperty] public float ScaleMin { get; set; } = 1.0f;
        [ZnProperty] public float ScaleMax { get; set; } = 1.0f;
        /// <summary>接地の埋め込み(m)。</summary>
        [ZnProperty] public float Sink { get; set; }
        /// <summary>相 A の隣セクタへのはみ出し上限(m)。</summary>
        [ZnProperty] public float MaxProtrusion { get; set; }
        /// <summary>地形法線の傾き上限(度。0 = 制限なし)。recipe には tan を書く。</summary>
        [ZnProperty] public float SlopeLimitDeg { get; set; }
    }

    /// <summary>予算(§5.2 budget)。</summary>
    public sealed class PlacementBudgetDefinition
    {
        /// <summary>セクタあたり上限(0 = 無制限 = wire 0xFFFFFFFF)。</summary>
        [ZnProperty] public int MaxPerSector { get; set; }
        /// <summary>0 = Low でも残す … 2 = High のみ(essential=true では無視)。</summary>
        [ZnProperty] public int QualityTier { get; set; }
    }

    /// <summary>
    /// 組み込みプリセット(傾斜 × 高度 × 密度ペイント。§5.3)。単位は設計値(度・m)。
    /// 量子化して native <c>BuildPresetPlacementViability</c> と同じ命令列になる(<c>PlacementProgramQuantizer</c>)。
    /// </summary>
    public sealed class PlacementPresetViability
    {
        [ZnProperty] public float SlopeMinDeg { get; set; }
        [ZnProperty] public float SlopeMaxDeg { get; set; } = 35.0f;
        [ZnProperty] public float SlopeFalloffDeg { get; set; } = 5.0f;
        [ZnProperty] public float HeightMin { get; set; } = -10000.0f;
        [ZnProperty] public float HeightMax { get; set; } = 10000.0f;
        [ZnProperty] public float HeightFalloff { get; set; } = 1.0f;
        /// <summary>密度ペイント層(<see cref="PlacementWorldDataLayer.None"/> = 無し)。</summary>
        [ZnProperty] public PlacementWorldDataLayer DensityLayer { get; set; } = PlacementWorldDataLayer.None;
    }

    /// <summary>
    /// 配置レイヤー(§5.2)。設計値(float/度/m)で持ち、焼きホストへは recipe('PLRC')で Q16.16 に量子化して渡す。
    /// <see cref="LayerGuid"/> は永続(候補 ID の種)。<see cref="FootprintLog2"/> を変えたら <see cref="LatticeVersion"/> を上げる
    /// (= そのレイヤーの候補 ID を全部無効にする。§6.5)。
    /// </summary>
    public sealed class PlacementLayerDefinition
    {
        /// <summary>永続 ID。詳細パネルには出さない(Guid は編集対象でない)。</summary>
        [Browsable(false)] [ZnProperty] public Guid LayerGuid { get; set; } = Guid.NewGuid();
        [ZnProperty] public string Name { get; set; } = "Layer";
        [ZnProperty] public int LatticeVersion { get; set; } = 1;
        [ZnProperty] public PlacementTier Tier { get; set; } = PlacementTier.Baked;
        /// <summary>衝突/ゲームプレイ関与 = 品質で省略不可。</summary>
        [ZnProperty] public bool Essential { get; set; }
        /// <summary>候補セル = 128 m / 2^k(3 = 16 m。0..8)。</summary>
        [ZnProperty] public int FootprintLog2 { get; set; } = 3;
        /// <summary>本 / 100 m²(子レイヤーでは「親 1 個あたりの期待本数」)。</summary>
        [ZnProperty] public float Density { get; set; } = 1.0f;
        /// <summary>0 = 全体と排他(u16)。</summary>
        [ZnProperty] public int ExclusionGroup { get; set; }
        [ZnProperty] public float PriorityRadius { get; set; }
        [ZnProperty] public int Priority { get; set; }
        /// <summary>255 = どのバイオームでも(u8)。</summary>
        [ZnProperty] public int BiomeId { get; set; } = 255;

        [ZnProperty] public List<PlacementSpeciesDefinition> Species { get; set; } = new();

        /// <summary>viability = グラフ(<see cref="Graph"/> が有効なとき)か、そうでなければ <see cref="Preset"/>。</summary>
        [ZnProperty] public HardAssetId<PlacementGraphAsset> Graph { get; set; }
        [ZnProperty] public PlacementPresetViability Preset { get; set; } = new();

        [ZnProperty] public PlacementRulesDefinition Rules { get; set; } = new();
        [ZnProperty] public PlacementBudgetDefinition Budget { get; set; } = new();

        /// <summary>子レイヤー(同じバイオーム内の <see cref="LayerGuid"/>)。バイオームエディタが専用 UI(チェックリスト)で編集する。</summary>
        [Browsable(false)] [ZnProperty] public List<Guid> Children { get; set; } = new();
        /// <summary>親 1 個あたりの子の試行数(u8)。</summary>
        [ZnProperty] public int ChildCount { get; set; }
        /// <summary>子の相対距離上限(m)。</summary>
        [ZnProperty] public float ChildOffsetMax { get; set; }

        /// <summary>根元パッチ半径/高さ(m。0 = 無し。§6.3 手順 6)。</summary>
        [ZnProperty] public float RootPatchRadius { get; set; }
        [ZnProperty] public float RootPatchHeight { get; set; }

        [Browsable(false)]
        public bool UsesGraph => Graph.IsValid;
    }
}
