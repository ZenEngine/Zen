using System.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection.Config;
using ZenEditor.Terrain;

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
        [DisplayName("反転")]
        [Description("逆向きに効かせる(盛る ⇄ 削る / 塗る → 引く / 置く → 消す)。Shift を押しながらドラッグしても一時的に反転する。「消す」道具はこれがオン")]
        public bool Invert { get; set; }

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

        [Category(CategoryName)]
        [DisplayName("フォールオフ")]
        [Description("内周から外周への重みの落ち方。Smooth = なだらか(既定)/ Linear = 直線 / Spherical = 丸い山(縁が急)/ Tip = 尖り(縁がなだらか)")]
        public TerrainBrushFalloff Falloff { get; set; } = TerrainBrushFalloff.Smooth;

        [Category(CategoryName)]
        [DisplayName("蓄積上限 (m)")]
        [Description("盛る / 削るで、1 ストロークの間に同じ場所を動かせる高さの上限(ストローク開始時から ± この値)。重ね塗りしても盛り上がり続けない。0 = 無制限")]
        [Min(0)]
        [Max(100)]
        [UIMin(0)]
        [UIMax(10)]
        public float Buildup { get; set; }

        [Category(CategoryName)]
        [DisplayName("形")]
        [Description("Circle = 円 / Alpha = 円にマスク画像を掛ける(画像の中心 = カーソル、辺 = 直径)/ Pattern = マスク画像をワールドに敷き詰めて掛ける(岩肌の模様など)")]
        public TerrainBrushShape Shape { get; set; } = TerrainBrushShape.Circle;

        [Category(CategoryName)]
        [DisplayName("マスク画像")]
        [Description("グレースケール PNG(白 = 効く、黒 = 効かない)。形が Alpha / Pattern のときに使う")]
        [FilePath(Extensions = "png", Title = "ブラシのマスク画像")]
        public string MaskPath { get; set; } = string.Empty;

        [Category(CategoryName)]
        [DisplayName("マスクの回転 (°)")]
        [Min(-360)]
        [Max(360)]
        public float MaskRotation { get; set; }

        [Category(CategoryName)]
        [DisplayName("模様の周期 (m)")]
        [Description("Pattern のとき、マスク画像 1 枚をワールドの何 m に敷き詰めるか")]
        [Min(0.1)]
        [Max(4096)]
        [UIMin(1)]
        [UIMax(256)]
        public float PatternScale { get; set; } = 16.0f;

        [Category(CategoryName)]
        [DisplayName("塗り方")]
        [Description("Weight 属性の塗り方。Add = 足す(Shift で引く)/ Set = 「塗る値」へ寄せる / Max = 「塗る値」より低いところだけ上げる / Min = 高いところだけ下げる")]
        public TerrainPaintBlend PaintBlend { get; set; } = TerrainPaintBlend.Add;

        [Category(CategoryName)]
        [DisplayName("塗りの蓄積上限")]
        [Description("1 ストロークの間に同じ場所の値を動かせる上限(0..1 = 0..255 に対応)。0 = 無制限")]
        [Min(0)]
        [Max(1)]
        public float PaintBuildup { get; set; }

        [Category(CategoryName)]
        [DisplayName("塗る値")]
        [Description("Id の属性に置くカテゴリ番号(0..255)。Weight の属性では Set / Max / Min の目標値。Shift で 0 に戻す")]
        [Min(0)]
        [Max(255)]
        public int PaintValue { get; set; } = 255;

        public void CopyFrom(ViewportService.TerrainBrushState state)
        {
            Radius = state.Radius;
            Strength = state.Strength;
            Hardness = state.Hardness;
            TargetHeight = state.TargetHeight;
            FlattenFromStart = state.FlattenFromStart;
            PenPressure = state.PenPressure;
            Invert = state.Invert;
            PaintValue = state.PaintValue;
            Falloff = state.Falloff;
            Buildup = state.Buildup;
            Shape = state.Shape;
            MaskPath = state.MaskPath;
            MaskRotation = state.MaskRotation;
            PatternScale = state.PatternScale;
            PaintBlend = state.PaintBlend;
            PaintBuildup = state.PaintBuildup;
        }

        public ViewportService.TerrainBrushState ApplyTo(ViewportService.TerrainBrushState state) => state with
        {
            Radius = System.Math.Clamp(Radius, 0.25f, 256.0f),
            Strength = System.Math.Clamp(Strength, 0.001f, 50.0f),
            Hardness = System.Math.Clamp(Hardness, 0.0f, 1.0f),
            TargetHeight = TargetHeight,
            FlattenFromStart = FlattenFromStart,
            PenPressure = PenPressure,
            Invert = Invert,
            PaintValue = System.Math.Clamp(PaintValue, 0, 255),
            Falloff = Falloff,
            Buildup = System.Math.Clamp(Buildup, 0.0f, 100.0f),
            Shape = Shape,
            MaskPath = MaskPath ?? string.Empty,
            MaskRotation = System.Math.Clamp(MaskRotation, -360.0f, 360.0f),
            PatternScale = System.Math.Clamp(PatternScale, 0.1f, 4096.0f),
            PaintBlend = PaintBlend,
            PaintBuildup = System.Math.Clamp(PaintBuildup, 0.0f, 1.0f),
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
