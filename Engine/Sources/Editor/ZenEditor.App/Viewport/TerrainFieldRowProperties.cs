using System.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection.Config;
using ZenEditor.Terrain;

namespace ZenEditor.App.Viewport
{
    /// <summary>参照の行の参照元(組み込みの Field。<see cref="TerrainFieldSources"/> の名前と 1:1)。</summary>
    public enum TerrainFieldReferenceSource
    {
        Slope,
        Height,
    }

    /// <summary>
    /// Terrain パネルで選んだ Field の行(Docs/Design/TerrainFields.md §3.1)を詳細パネルで編集するための写し(行の実体を直接読み書きする)。
    /// 目・錠は一覧の行のアイコンで操作する(詳細に二重に出さない)。編集は Undo に積み、dirty 化とライブ cook は TerrainEditContribution。
    /// </summary>
    public sealed class TerrainFieldRowProperties
    {
        public const string CategoryName = "行";

        private readonly TerrainFieldRow _row;

        /// <summary>既定値の比較用(詳細パネルの「既定に戻す」)。</summary>
        public TerrainFieldRowProperties() : this(new TerrainFieldRow()) { }

        public TerrainFieldRowProperties(TerrainFieldRow row) => _row = row;

        public TerrainFieldRow Row => _row;

        [Category(CategoryName)]
        [DisplayName("名前")]
        public string Name { get => _row.Name; set => _row.Name = value ?? string.Empty; }

        [Category(CategoryName)]
        [DisplayName("参照元")]
        [Description("値を読む Field(Slope = 傾斜 度 / Height = 高さ m)。地形の形を変えるとこの行の結果も追従する")]
        public TerrainFieldReferenceSource Source
        {
            get => _row.Source == TerrainFieldSources.Height ? TerrainFieldReferenceSource.Height : TerrainFieldReferenceSource.Slope;
            set => _row.Source = value == TerrainFieldReferenceSource.Height ? TerrainFieldSources.Height : TerrainFieldSources.Slope;
        }

        [Category(CategoryName)]
        [DisplayName("入力 最小")]
        [Description("参照元の値がこれ以下 → 出力 最小(傾斜 = 度・高さ = m)")]
        public float InMin { get => _row.InMin; set => _row.InMin = value; }

        [Category(CategoryName)]
        [DisplayName("入力 最大")]
        [Description("参照元の値がこれ以上 → 出力 最大。その間は直線でつなぐ")]
        public float InMax { get => _row.InMax; set => _row.InMax = value; }

        [Category(CategoryName)]
        [DisplayName("出力 最小")]
        [Description("0..1。最小 > 最大 にすると反転(急な所ほど小さく など)")]
        [Min(0)]
        [Max(1)]
        public float OutMin { get => _row.OutMin; set => _row.OutMin = value; }

        [Category(CategoryName)]
        [DisplayName("出力 最大")]
        [Min(0)]
        [Max(1)]
        public float OutMax { get => _row.OutMax; set => _row.OutMax = value; }
    }
}
