using System;
using System.ComponentModel;
using ZenEditor.Ipc;
using ZenEditor.Reflection.Config;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// Terrain パネル「生成・ベイク」の侵食パラメータ(詳細パネルで編集。ツールの設定なので Undo なし)。
    /// よく触る値を「侵食」、液滴シミュレーションの細かい係数を「侵食(詳細)」に分ける。
    /// </summary>
    public sealed class TerrainErosionSettings
    {
        public const string CategoryName = "侵食";
        public const string AdvancedCategoryName = "侵食(詳細)";

        [Category(CategoryName)]
        [DisplayName("雨粒の数")]
        [Description("流す水滴の数。多いほど谷が深く刻まれる(時間もかかる)")]
        [Min(1000)]
        [Max(5000000)]
        [UIMin(10000)]
        [UIMax(1000000)]
        public uint DropletCount { get; set; } = 200000;

        [Category(CategoryName)]
        [DisplayName("削る強さ")]
        [Description("水が地面を削る速さ")]
        [Min(0)]
        [Max(1)]
        public float ErodeSpeed { get; set; } = 0.3f;

        [Category(CategoryName)]
        [DisplayName("積もる強さ")]
        [Description("運んだ土砂を落とす速さ(大きいほど谷底や裾野に土が溜まる)")]
        [Min(0)]
        [Max(1)]
        public float DepositSpeed { get; set; } = 0.3f;

        [Category(CategoryName)]
        [DisplayName("崩落角 (度)")]
        [Description("これより急な斜面は崩れて(熱侵食)なだらかになる")]
        [Min(5)]
        [Max(85)]
        public float TalusAngleDegrees { get; set; } = 35.0f;

        [Category(CategoryName)]
        [DisplayName("崩落の回数")]
        [Description("熱侵食の反復回数(0 = 崩さない)")]
        [Min(0)]
        [Max(128)]
        public uint ThermalIterations { get; set; } = 8;

        [Category(CategoryName)]
        [DisplayName("乱数シード")]
        [Description("同じ値なら同じ結果になる")]
        public uint Seed { get; set; } = 1;

        [Category(AdvancedCategoryName)]
        [DisplayName("慣性")]
        [Min(0)]
        [Max(1)]
        public float Inertia { get; set; } = 0.05f;

        [Category(AdvancedCategoryName)]
        [DisplayName("運搬量")]
        [Min(0)]
        [Max(32)]
        public float SedimentCapacityFactor { get; set; } = 4.0f;

        [Category(AdvancedCategoryName)]
        [DisplayName("最小運搬量")]
        [Min(0)]
        [Max(1)]
        public float MinSedimentCapacity { get; set; } = 0.01f;

        [Category(AdvancedCategoryName)]
        [DisplayName("蒸発の速さ")]
        [Min(0)]
        [Max(1)]
        public float EvaporateSpeed { get; set; } = 0.01f;

        [Category(AdvancedCategoryName)]
        [DisplayName("重力")]
        [Min(0)]
        [Max(32)]
        public float Gravity { get; set; } = 4.0f;

        [Category(AdvancedCategoryName)]
        [DisplayName("水滴の寿命")]
        [Min(1)]
        [Max(512)]
        public uint MaxLifetime { get; set; } = 64;

        [Category(AdvancedCategoryName)]
        [DisplayName("削る範囲")]
        [Min(1)]
        [Max(8)]
        public uint ErosionRadius { get; set; } = 3;

        [Category(AdvancedCategoryName)]
        [DisplayName("崩れる速さ")]
        [Min(0)]
        [Max(1)]
        public float ThermalRate { get; set; } = 0.5f;

        public TerrainErosionBakeOptions ToOptions() => new()
        {
            Seed = Seed,
            DropletCount = Math.Clamp(DropletCount, 1000u, 5000000u),
            MaxLifetime = Math.Clamp(MaxLifetime, 1u, 512u),
            ErosionRadius = Math.Clamp(ErosionRadius, 1u, 8u),
            ThermalIterations = Math.Min(ThermalIterations, 128u),
            Inertia = Inertia,
            SedimentCapacityFactor = SedimentCapacityFactor,
            MinSedimentCapacity = MinSedimentCapacity,
            DepositSpeed = DepositSpeed,
            ErodeSpeed = ErodeSpeed,
            EvaporateSpeed = EvaporateSpeed,
            Gravity = Gravity,
            ThermalTalusTan = MathF.Tan(Math.Clamp(TalusAngleDegrees, 5.0f, 85.0f) * MathF.PI / 180.0f),
            ThermalRate = ThermalRate,
        };
    }
}
