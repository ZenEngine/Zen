using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Data;
using Avalonia.Input;
using Avalonia.Media;
using Avalonia.Media.Immutable;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 多ストップのグラデーション帯(ランプ)。<see cref="ColorGradient"/> を描き、ストップのつまみを直接操作する。
    /// <list type="bullet">
    ///   <item>帯の下 = 色ストップのつまみ、帯の上 = 不透明度ストップのつまみ(<see cref="ShowAlpha"/> で非表示可)。</item>
    ///   <item>つまみを押す = 選択、ドラッグ = 位置移動。つまみ列の空き部分を押す = その位置の評価値でストップ追加(そのままドラッグ可)。</item>
    ///   <item>つまみをダブルクリック = <see cref="StopActivated"/>(ホスト/編集子が色ピッカーを開く)。Delete = 選択ストップ削除(各軌道 1 本は残す)。</item>
    ///   <item>ドラッグ/追加/削除は <see cref="EditStarted"/>〜<see cref="EditEnded"/> で括る(ホストはこの間を 1 件の Undo にまとめる)。</item>
    /// </list>
    /// 値は線形 RGB。帯の表示は <see cref="IsSrgbPreview"/> に従って sRGB 符号化する(ColorPickerButton と同じ規約)。
    /// </summary>
    public class ColorGradientRamp : Control
    {
        public static readonly StyledProperty<ColorGradient?> GradientProperty =
            AvaloniaProperty.Register<ColorGradientRamp, ColorGradient?>(nameof(Gradient));

        public static readonly StyledProperty<GradientStopRef?> SelectedStopProperty =
            AvaloniaProperty.Register<ColorGradientRamp, GradientStopRef?>(
                nameof(SelectedStop), defaultBindingMode: BindingMode.TwoWay);

        public static readonly StyledProperty<bool> ShowAlphaProperty =
            AvaloniaProperty.Register<ColorGradientRamp, bool>(nameof(ShowAlpha), true);

        public static readonly StyledProperty<bool> IsSrgbPreviewProperty =
            AvaloniaProperty.Register<ColorGradientRamp, bool>(nameof(IsSrgbPreview), true);

        /// <summary>帯とつまみの枠色(既定 = ZenControlsBorderBrush)。</summary>
        public static readonly StyledProperty<IBrush?> BorderBrushProperty =
            AvaloniaProperty.Register<ColorGradientRamp, IBrush?>(nameof(BorderBrush));

        /// <summary>選択つまみの縁色(既定 = ZenControlsAccentBrush)。</summary>
        public static readonly StyledProperty<IBrush?> AccentBrushProperty =
            AvaloniaProperty.Register<ColorGradientRamp, IBrush?>(nameof(AccentBrush));

        // ---- 寸法(DIP)----
        /// <summary>つまみ列の高さ(三角 + 箱)。</summary>
        internal const double HandleRowHeight = 13.0;
        /// <summary>つまみ箱の半幅。帯はこの分だけ左右に寄せ、位置 0/1 のつまみが欠けないようにする。</summary>
        internal const double HandleHalfWidth = 5.0;
        private const double HandleBoxHeight = 9.0;
        private const double HandleTipHeight = HandleRowHeight - HandleBoxHeight;
        private const double CornerRadius = 3.0;
        private const double MinBandHeight = 8.0;

        private static readonly ImmutablePen HandleOutline = new(new ImmutableSolidColorBrush(Color.FromArgb(0xC0, 0, 0, 0)), 1);
        private static readonly ImmutableSolidColorBrush HandleFace = new(Colors.White);

        private bool _dragging;
        private GradientStopRef? _dragStop;
        private bool _editing;

        static ColorGradientRamp()
        {
            FocusableProperty.OverrideDefaultValue<ColorGradientRamp>(true);
            AffectsRender<ColorGradientRamp>(
                GradientProperty, SelectedStopProperty, ShowAlphaProperty, IsSrgbPreviewProperty,
                BorderBrushProperty, AccentBrushProperty);
            AffectsMeasure<ColorGradientRamp>(ShowAlphaProperty);
        }

        public ColorGradientRamp()
        {
            ControlResources.Ensure();
            this.Bind(BorderBrushProperty, this.GetResourceObservable("ZenControlsBorderBrush"));
            this.Bind(AccentBrushProperty, this.GetResourceObservable("ZenControlsAccentBrush"));
            MinHeight = HandleRowHeight * 2 + 18;
        }

        /// <summary>ドラッグ/追加/削除の開始。ホストは <see cref="ColorGradient.Snapshot"/> を取って Undo の before にする。</summary>
        public event Action? EditStarted;

        /// <summary>ドラッグ/追加/削除の終了。</summary>
        public event Action? EditEnded;

        /// <summary>つまみのダブルクリック。編集子はこれで色ピッカーを開く。</summary>
        public event Action<GradientStopRef>? StopActivated;

        public ColorGradient? Gradient { get => GetValue(GradientProperty); set => SetValue(GradientProperty, value); }
        public GradientStopRef? SelectedStop { get => GetValue(SelectedStopProperty); set => SetValue(SelectedStopProperty, value); }
        public bool ShowAlpha { get => GetValue(ShowAlphaProperty); set => SetValue(ShowAlphaProperty, value); }
        public bool IsSrgbPreview { get => GetValue(IsSrgbPreviewProperty); set => SetValue(IsSrgbPreviewProperty, value); }
        public IBrush? BorderBrush { get => GetValue(BorderBrushProperty); set => SetValue(BorderBrushProperty, value); }
        public IBrush? AccentBrush { get => GetValue(AccentBrushProperty); set => SetValue(AccentBrushProperty, value); }

        /// <summary>編集中(ボタン押下〜離す)か。ホストは外部変更の再読込をこれで抑止する。</summary>
        public bool IsEditing => _editing;

        // ---- レイアウト ----

        /// <summary>帯の矩形(つまみ列と左右の半幅を除いた部分)。</summary>
        internal Rect BandRect
        {
            get
            {
                double top = ShowAlpha ? HandleRowHeight : 0;
                double h = Math.Max(MinBandHeight, Bounds.Height - top - HandleRowHeight);
                return new Rect(HandleHalfWidth, top, Math.Max(0, Bounds.Width - HandleHalfWidth * 2), h);
            }
        }

        /// <summary>位置 0..1 → x(帯座標)。</summary>
        internal double PositionToX(float position)
        {
            Rect band = BandRect;
            return band.X + Math.Clamp(position, 0f, 1f) * band.Width;
        }

        /// <summary>x → 位置 0..1(クランプ)。</summary>
        internal float XToPosition(double x)
        {
            Rect band = BandRect;
            return band.Width <= 0 ? 0f : (float)Math.Clamp((x - band.X) / band.Width, 0.0, 1.0);
        }

        /// <summary>つまみの箱の矩形(つまみ列内)。</summary>
        internal Rect HandleRect(GradientTrack track, float position)
        {
            double x = PositionToX(position);
            Rect band = BandRect;
            double y = track == GradientTrack.Color
                ? band.Bottom + HandleTipHeight
                : band.Y - HandleRowHeight;
            return new Rect(x - HandleHalfWidth, y, HandleHalfWidth * 2, HandleBoxHeight);
        }

        /// <summary>点がどのつまみ列にあるか(帯や外側なら null)。</summary>
        internal GradientTrack? TrackAt(Point p)
        {
            Rect band = BandRect;
            if (p.Y >= band.Bottom && p.Y <= band.Bottom + HandleRowHeight)
            {
                return GradientTrack.Color;
            }
            if (ShowAlpha && p.Y >= band.Y - HandleRowHeight && p.Y < band.Y)
            {
                return GradientTrack.Alpha;
            }
            return null;
        }

        /// <summary>点の下のつまみ(重なりは後ろ = 位置の大きい方を優先。選択中は最優先)。</summary>
        internal GradientStopRef? HitTestHandle(Point p)
        {
            if (Gradient is not { } g || TrackAt(p) is not { } track)
            {
                return null;
            }
            const double slop = 1.5;
            GradientStopRef? hit = null;
            if (track == GradientTrack.Color)
            {
                foreach (ColorGradientStop s in g.ColorStops)
                {
                    var r = new Rect(HandleRect(track, s.Position).Position, new Size(HandleHalfWidth * 2, HandleRowHeight)).Inflate(slop);
                    // 色つまみは箱の上に三角が乗るので、当たりは列全高で取る。
                    r = r.WithY(BandRect.Bottom - slop);
                    if (r.Contains(p))
                    {
                        var candidate = new GradientStopRef(track, s.Id);
                        if (SelectedStop == candidate)
                        {
                            return candidate;
                        }
                        hit = candidate;
                    }
                }
            }
            else
            {
                foreach (AlphaGradientStop s in g.AlphaStops)
                {
                    var r = new Rect(HandleRect(track, s.Position).Position, new Size(HandleHalfWidth * 2, HandleRowHeight)).Inflate(slop);
                    if (r.Contains(p))
                    {
                        var candidate = new GradientStopRef(track, s.Id);
                        if (SelectedStop == candidate)
                        {
                            return candidate;
                        }
                        hit = candidate;
                    }
                }
            }
            return hit;
        }

        // ---- 描画 ----

        public override void Render(DrawingContext context)
        {
            // 当たり判定は描いたものにしか付かないので、つまみ列の空き(何も描かない)もクリックできるよう全域を透明で塗る。
            context.FillRectangle(Brushes.Transparent, new Rect(Bounds.Size));
            Rect band = BandRect;
            if (band.Width < 2 || band.Height < 2)
            {
                return;
            }
            var rr = new RoundedRect(band.Deflate(0.5), CornerRadius);
            ImmutablePen? border = BorderBrush is { } b ? new ImmutablePen(b.ToImmutable(), 1) : null;

            if (Gradient is not { } g)
            {
                context.DrawRectangle(null, border, rr);
                return;
            }

            using (context.PushClip(rr))
            {
                if (ShowAlpha)
                {
                    ColorGradientSlider.DrawCheckerboard(context, band);
                }
                context.FillRectangle(BuildBandBrush(g, ShowAlpha, IsSrgbPreview), band);
            }
            context.DrawRectangle(null, border, rr);

            // つまみ(色 = 帯の下、不透明度 = 帯の上)。選択中のものは最後に描いて前面に出す。
            GradientStopRef? selected = SelectedStop;
            foreach (ColorGradientStop s in g.ColorStops)
            {
                var stopRef = new GradientStopRef(GradientTrack.Color, s.Id);
                if (stopRef != selected)
                {
                    DrawHandle(context, GradientTrack.Color, s.Position, DisplayColor(s.Color, IsSrgbPreview), false);
                }
            }
            if (ShowAlpha)
            {
                foreach (AlphaGradientStop s in g.AlphaStops)
                {
                    var stopRef = new GradientStopRef(GradientTrack.Alpha, s.Id);
                    if (stopRef != selected)
                    {
                        DrawHandle(context, GradientTrack.Alpha, s.Position, AlphaDisplayColor(s.Alpha), false);
                    }
                }
            }
            if (selected is { } sel)
            {
                if (sel.Track == GradientTrack.Color && g.TryGetColorStop(sel.Id, out ColorGradientStop cs))
                {
                    DrawHandle(context, GradientTrack.Color, cs.Position, DisplayColor(cs.Color, IsSrgbPreview), true);
                }
                else if (sel.Track == GradientTrack.Alpha && ShowAlpha && g.TryGetAlphaStop(sel.Id, out AlphaGradientStop @as))
                {
                    DrawHandle(context, GradientTrack.Alpha, @as.Position, AlphaDisplayColor(@as.Alpha), true);
                }
            }
        }

        private void DrawHandle(DrawingContext context, GradientTrack track, float position, Color fill, bool selected)
        {
            Rect box = HandleRect(track, position);
            double cx = box.Center.X;
            Rect band = BandRect;

            // 三角(帯へ向く尖り)+箱。
            var tip = new StreamGeometry();
            using (StreamGeometryContext gc = tip.Open())
            {
                if (track == GradientTrack.Color)
                {
                    gc.BeginFigure(new Point(cx, band.Bottom), true);
                    gc.LineTo(new Point(box.Right, box.Y));
                    gc.LineTo(new Point(box.X, box.Y));
                }
                else
                {
                    gc.BeginFigure(new Point(cx, band.Y), true);
                    gc.LineTo(new Point(box.X, box.Bottom));
                    gc.LineTo(new Point(box.Right, box.Bottom));
                }
                gc.EndFigure(true);
            }
            IPen outline = selected && AccentBrush is { } accent
                ? new ImmutablePen(accent.ToImmutable(), 2)
                : HandleOutline;
            context.DrawGeometry(HandleFace, outline, tip);
            context.DrawRectangle(HandleFace, outline, new RoundedRect(box.Deflate(0.5), 1.5));
            // 中身の色は箱の内側 1px を残して塗る(白縁が残り、暗い色でも輪郭が立つ)。
            context.FillRectangle(new ImmutableSolidColorBrush(fill), box.Deflate(2));
        }

        private static Color DisplayColor(RgbaF c, bool srgb) => srgb
            ? c.ToSrgb()
            : Color.FromArgb(ColorMath.ToByte(c.A), ColorMath.ToByte(c.R), ColorMath.ToByte(c.G), ColorMath.ToByte(c.B));

        /// <summary>不透明度つまみの中身 = 黒〜白の灰(0 = 黒、1 = 白)。</summary>
        private static Color AlphaDisplayColor(float a)
        {
            byte v = ColorMath.ToByte(a);
            return Color.FromRgb(v, v, v);
        }

        /// <summary>
        /// 帯のブラシ。線形補間は sRGB 表示だと直線にならないので区間ごとに細かく標本化し、ステップは境界に同オフセット 2 点で段を作る。
        /// </summary>
        internal static LinearGradientBrush BuildBandBrush(ColorGradient g, bool withAlpha, bool srgb)
        {
            var brush = new LinearGradientBrush
            {
                StartPoint = new RelativePoint(0, 0.5, RelativeUnit.Relative),
                EndPoint = new RelativePoint(1, 0.5, RelativeUnit.Relative),
            };
            Color At(float t)
            {
                RgbaF c = g.Evaluate(t);
                if (!withAlpha)
                {
                    c = new RgbaF(c.R, c.G, c.B, 1f);
                }
                return DisplayColor(c, srgb);
            }

            // 分割点 = 両軌道のストップ位置 + 両端(重複除去・昇順)。
            var breaks = new List<float>(g.ColorStops.Count + g.AlphaStops.Count + 2) { 0f, 1f };
            foreach (ColorGradientStop s in g.ColorStops)
            {
                breaks.Add(s.Position);
            }
            if (withAlpha)
            {
                foreach (AlphaGradientStop s in g.AlphaStops)
                {
                    breaks.Add(s.Position);
                }
            }
            breaks.Sort();
            int w = 0;
            for (int i = 0; i < breaks.Count; i++)
            {
                if (w == 0 || breaks[i] > breaks[w - 1])
                {
                    breaks[w++] = breaks[i];
                }
            }
            breaks.RemoveRange(w, breaks.Count - w);

            if (g.Interpolation == GradientInterpolation.Constant)
            {
                brush.GradientStops.Add(new GradientStop(At(0f), 0));
                for (int i = 1; i < breaks.Count; i++)
                {
                    float p = breaks[i];
                    brush.GradientStops.Add(new GradientStop(At(MathF.BitDecrement(p)), p));
                    brush.GradientStops.Add(new GradientStop(At(p), p));
                }
                return brush;
            }

            const int subdivisions = 8;
            brush.GradientStops.Add(new GradientStop(At(0f), 0));
            for (int i = 1; i < breaks.Count; i++)
            {
                float a = breaks[i - 1];
                float b = breaks[i];
                for (int k = 1; k <= subdivisions; k++)
                {
                    float t = a + (b - a) * (k / (float)subdivisions);
                    brush.GradientStops.Add(new GradientStop(At(t), t));
                }
            }
            return brush;
        }

        // ---- 入力 ----

        protected override Size MeasureOverride(Size availableSize)
        {
            double h = (ShowAlpha ? HandleRowHeight * 2 : HandleRowHeight) + 18;
            return new Size(double.IsInfinity(availableSize.Width) ? 200 : availableSize.Width, Math.Max(h, MinHeight));
        }

        protected override void OnPointerPressed(PointerPressedEventArgs e)
        {
            base.OnPointerPressed(e);
            if (Gradient is not { } g)
            {
                return;
            }
            PointerPoint pp = e.GetCurrentPoint(this);
            Point p = pp.Position;
            Focus();

            if (pp.Properties.IsRightButtonPressed)
            {
                if (HitTestHandle(p) is { } rightHit)
                {
                    SetCurrentValue(SelectedStopProperty, rightHit);
                }
                return; // コンテキストメニューはホスト(ContextFlyout)に任せる。
            }
            if (!pp.Properties.IsLeftButtonPressed)
            {
                return;
            }

            if (HitTestHandle(p) is { } hit)
            {
                SetCurrentValue(SelectedStopProperty, hit);
                if (e.ClickCount == 2)
                {
                    StopActivated?.Invoke(hit);
                    e.Handled = true;
                    return;
                }
                BeginEdit();
                _dragging = true;
                _dragStop = hit;
                e.Pointer.Capture(this);
                e.Handled = true;
                return;
            }

            if (TrackAt(p) is { } track)
            {
                // 空きを押した = その位置の評価値でストップを追加し、そのままドラッグへ。
                BeginEdit();
                uint id = g.AddStopAt(track, XToPosition(p.X));
                var added = new GradientStopRef(track, id);
                SetCurrentValue(SelectedStopProperty, added);
                _dragging = true;
                _dragStop = added;
                e.Pointer.Capture(this);
                e.Handled = true;
            }
        }

        protected override void OnPointerMoved(PointerEventArgs e)
        {
            base.OnPointerMoved(e);
            if (_dragging && _dragStop is { } stop && Gradient is { } g)
            {
                g.MoveStop(stop, XToPosition(e.GetPosition(this).X));
                InvalidateVisual();
            }
        }

        protected override void OnPointerReleased(PointerReleasedEventArgs e)
        {
            base.OnPointerReleased(e);
            if (_dragging)
            {
                _dragging = false;
                _dragStop = null;
                e.Pointer.Capture(null);
                EndEdit();
            }
        }

        protected override void OnPointerCaptureLost(PointerCaptureLostEventArgs e)
        {
            base.OnPointerCaptureLost(e);
            if (_dragging)
            {
                _dragging = false;
                _dragStop = null;
                EndEdit();
            }
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            base.OnKeyDown(e);
            if (e.Handled || Gradient is not { } g)
            {
                return;
            }
            if (e.Key is Key.Delete or Key.Back && SelectedStop is { } sel)
            {
                e.Handled = DeleteStop(sel);
            }
            else if (e.Key is Key.Left or Key.Right && SelectedStop is { } s2 && g.PositionOf(s2) is { } pos)
            {
                float step = (e.KeyModifiers & KeyModifiers.Shift) != 0 ? 0.1f : 0.01f;
                BeginEdit();
                g.MoveStop(s2, pos + (e.Key == Key.Left ? -step : step));
                EndEdit();
                e.Handled = true;
            }
        }

        /// <summary>選択ストップを削除し、隣(位置が近い方)を選び直す。最後の 1 本なら false。</summary>
        public bool DeleteStop(GradientStopRef stop)
        {
            if (Gradient is not { } g || g.PositionOf(stop) is not { } pos)
            {
                return false;
            }
            BeginEdit();
            bool removed = g.RemoveStop(stop);
            if (removed)
            {
                SetCurrentValue(SelectedStopProperty, NearestStop(g, stop.Track, pos));
            }
            EndEdit();
            InvalidateVisual();
            return removed;
        }

        private static GradientStopRef? NearestStop(ColorGradient g, GradientTrack track, float pos)
        {
            uint? best = null;
            float bestDist = float.MaxValue;
            if (track == GradientTrack.Color)
            {
                foreach (ColorGradientStop s in g.ColorStops)
                {
                    float d = Math.Abs(s.Position - pos);
                    if (d < bestDist) { bestDist = d; best = s.Id; }
                }
            }
            else
            {
                foreach (AlphaGradientStop s in g.AlphaStops)
                {
                    float d = Math.Abs(s.Position - pos);
                    if (d < bestDist) { bestDist = d; best = s.Id; }
                }
            }
            return best is { } id ? new GradientStopRef(track, id) : null;
        }

        private void BeginEdit()
        {
            if (!_editing)
            {
                _editing = true;
                EditStarted?.Invoke();
            }
        }

        private void EndEdit()
        {
            if (_editing)
            {
                _editing = false;
                EditEnded?.Invoke();
            }
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == GradientProperty)
            {
                if (change.OldValue is ColorGradient old)
                {
                    old.Changed -= OnGradientChanged;
                }
                if (change.NewValue is ColorGradient now)
                {
                    now.Changed += OnGradientChanged;
                }
                SetCurrentValue(SelectedStopProperty, null);
            }
        }

        private void OnGradientChanged(GradientStopRef? _)
        {
            // 選択が消えていたら外す(Restore や外部削除)。
            if (SelectedStop is { } sel && Gradient is { } g && g.PositionOf(sel) == null)
            {
                SetCurrentValue(SelectedStopProperty, null);
            }
            InvalidateVisual();
        }
    }
}
