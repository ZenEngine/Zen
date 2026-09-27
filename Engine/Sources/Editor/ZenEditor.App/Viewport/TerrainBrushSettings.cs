using System.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection.Config;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// Terrain パネルの「ブラシ設定」を詳細パネルで編集するための値(ProceduralLandscape.md §8.2 (g))。
    /// 真実は <see cref="ViewportService.TerrainBrush"/>(ランタイムへ全量送る宣言的状態)で、これはその写し。
    /// 詳細パネルの編集 → <see cref="ApplyTo"/> で真実へ、真実の変化(ショートカット等)→ <see cref="CopyFrom"/> で写しへ。
    /// ブラシ設定はツールの状態(地形の中身ではない)なので Undo に積まない。
    /// </summary>
    public sealed class TerrainBrushSettings
    {
        public const string CategoryName = "ブラシ設定";

        [Category(CategoryName)]
        [DisplayName("半径 (m)")]
        [Description("ブラシ円の外周。[ / ] で小さく / 大きく(ビューポート内)")]
        [Min(0.25)]
        [Max(256)]
        [UIMin(0.5)]
        [UIMax(64)]
        public float Radius { get; set; } = 8.0f;

        [Category(CategoryName)]
        [DisplayName("強さ")]
        [Description("盛る / 削る: 1 スタンプで動かす高さ (m)。滑らか / 消す: 1 スタンプで寄せる割合 (0..1)。Shift を押しながらドラッグすると盛る ⇄ 削るが逆になる")]
        [Min(0.001)]
        [Max(50)]
        [UIMin(0.01)]
        [UIMax(2)]
        public float Strength { get; set; } = 0.5f;

        [Category(CategoryName)]
        [DisplayName("硬さ")]
        [Description("内側の平らな部分の比率(0 = 端までなだらか、1 = 円柱)。円の内周 = 半径 × 硬さ")]
        [Min(0)]
        [Max(1)]
        public float Hardness { get; set; } = 0.5f;

        [Category(CategoryName)]
        [DisplayName("筆圧で強さ")]
        [Description("ペンタブレットの筆圧を強さに掛ける(盛る/削る/塗る)。マウスは常に全圧。オフで筆圧を無視")]
        public bool PenPressure { get; set; } = true;

        [Category(CategoryName)]
        [DisplayName("開始点に均す")]
        [Description("オン = ドラッグを始めた地点の地表の高さへ均す(UE / Decima と同じ)。オフ = 目標高さへ均す")]
        public bool FlattenFromStart { get; set; } = true;

        [Category(CategoryName)]
        [DisplayName("目標高さ (m)")]
        [Description("均すブラシが寄せる高さ(ワールド Y)。「開始地点の高さに均す」がオフのときだけ使う")]
        public float TargetHeight { get; set; }

        public void CopyFrom(ViewportService.TerrainBrushState state)
        {
            Radius = state.Radius;
            Strength = state.Strength;
            Hardness = state.Hardness;
            TargetHeight = state.TargetHeight;
            FlattenFromStart = state.FlattenFromStart;
            PenPressure = state.PenPressure;
        }

        public ViewportService.TerrainBrushState ApplyTo(ViewportService.TerrainBrushState state) => state with
        {
            Radius = System.Math.Clamp(Radius, 0.25f, 256.0f),
            Strength = System.Math.Clamp(Strength, 0.001f, 50.0f),
            Hardness = System.Math.Clamp(Hardness, 0.0f, 1.0f),
            TargetHeight = TargetHeight,
            FlattenFromStart = FlattenFromStart,
            PenPressure = PenPressure,
        };
    }

    /// <summary>
    /// 「選択中のレイヤー」を詳細パネルで編集するための中継(<see cref="TerrainEditLayer"/> をそのまま渡すと
    /// Id(Guid)や Kind まで行になるため、見せる項目だけを持つ)。読み書きはそのまま層へ通る。
    /// 変更後の追従(寄与の差の base 補正・書き込み先の見直し)は TerrainEditContribution が
    /// <see cref="TerrainToolState.NotifyLayerEdited"/> で受ける。
    /// </summary>
    public sealed class TerrainLayerProperties
    {
        public const string CategoryName = "レイヤー";
        public const string AdvancedCategoryName = "レイヤー(詳細)";

        private readonly TerrainEditLayer _layer;

        /// <summary>既定値の比較用(詳細パネルの「既定に戻す」)。</summary>
        public TerrainLayerProperties() : this(new TerrainEditLayer()) { }

        public TerrainLayerProperties(TerrainEditLayer layer) => _layer = layer;

        public TerrainEditLayer Layer => _layer;

        [Category(CategoryName)]
        [DisplayName("名前")]
        public string Name { get => _layer.Name; set => _layer.Name = value ?? string.Empty; }

        [Category(CategoryName)]
        [DisplayName("表示")]
        [Description("非表示のレイヤーは地形に反映されず、ブラシでも描けない")]
        public bool Visible { get => _layer.Visible; set => _layer.Visible = value; }

        [Category(CategoryName)]
        [DisplayName("ロック")]
        [Description("ロック中のレイヤーにはブラシで描けない")]
        public bool Locked { get => _layer.Locked; set => _layer.Locked = value; }

        [Category(CategoryName)]
        [DisplayName("不透明度")]
        [Description("このレイヤーの高さの効き具合(1 = そのまま、0 = 無効、負 = 反転)")]
        [Min(-1)]
        [Max(1)]
        public float HeightAlpha { get => _layer.HeightAlpha; set => _layer.HeightAlpha = value; }

        [Category(AdvancedCategoryName)]
        [DisplayName("高さの単位 (m)")]
        [Description("差分 1 段あたりの高さ。既定 0.01 m(±327 m まで)。変えると既存の起伏も拡大・縮小される")]
        [Min(0.0001)]
        [Max(1)]
        public float HeightUnit { get => _layer.HeightUnit; set => _layer.HeightUnit = value; }

        [Category(AdvancedCategoryName)]
        [DisplayName("マテリアルの効き")]
        [Description("このレイヤーのマテリアル塗りの効き具合(0..1)。変更は自動で cook し直して反映(保存は不要)")]
        [Min(0)]
        [Max(1)]
        public float WeightAlpha { get => _layer.WeightAlpha; set => _layer.WeightAlpha = value; }
    }
}
