using System;
using System.Globalization;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Documents;
using Avalonia.Input;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Platform;
using ZenEditor.WorldPartition.Model;

namespace ZenEditor.WorldPartition.Views
{
    /// <summary>
    /// 真上から見たレベル地図(自前描画)。<see cref="State"/> の内容(グリッド/ロード領域/配置物/矩形選択)を描き、
    /// ポインタ入力を <see cref="WorldMapState"/> へ渡す。色は StyledProperty(既定値はダークテーマ向け)。
    /// キー: L = 選択セルをロード / U = アンロード / Esc = 選択解除 / F = 全体表示。
    /// </summary>
    public sealed class WorldPartitionMapView : Control
    {
        public static readonly StyledProperty<WorldMapState?> StateProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, WorldMapState?>(nameof(State));

        public static readonly StyledProperty<IBrush?> BackgroundProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(Background), new SolidColorBrush(Color.Parse("#141619")));

        public static readonly StyledProperty<IBrush?> GridLineBrushProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(GridLineBrush), new SolidColorBrush(Color.Parse("#2A2F35")));

        public static readonly StyledProperty<IBrush?> GridMajorLineBrushProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(GridMajorLineBrush), new SolidColorBrush(Color.Parse("#3A4149")));

        public static readonly StyledProperty<IBrush?> AxisXBrushProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(AxisXBrush), new SolidColorBrush(Color.Parse("#A0D64545")));

        public static readonly StyledProperty<IBrush?> AxisZBrushProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(AxisZBrush), new SolidColorBrush(Color.Parse("#A04A78D6")));

        public static readonly StyledProperty<IBrush?> LabelBrushProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(LabelBrush), new SolidColorBrush(Color.Parse("#6B7580")));

        public static readonly StyledProperty<IBrush?> LoadedFillBrushProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(LoadedFillBrush), new SolidColorBrush(Color.Parse("#3327A85F")));

        public static readonly StyledProperty<IBrush?> LoadedBorderBrushProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(LoadedBorderBrush), new SolidColorBrush(Color.Parse("#CC34C46F")));

        public static readonly StyledProperty<IBrush?> SelectionFillBrushProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(SelectionFillBrush), new SolidColorBrush(Color.Parse("#2E4C8DFF")));

        public static readonly StyledProperty<IBrush?> SelectionBorderBrushProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(SelectionBorderBrush), new SolidColorBrush(Color.Parse("#FF6EA8FF")));

        public static readonly StyledProperty<IBrush?> EntityBrushProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(EntityBrush), new SolidColorBrush(Color.Parse("#C8D0D8")));

        public static readonly StyledProperty<IBrush?> EntityFootprintBrushProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(EntityFootprintBrush), new SolidColorBrush(Color.Parse("#66C8D0D8")));

        public static readonly StyledProperty<IBrush?> EntitySelectedBrushProperty =
            AvaloniaProperty.Register<WorldPartitionMapView, IBrush?>(nameof(EntitySelectedBrush), new SolidColorBrush(Color.Parse("#FFFFB340")));

        public static readonly StyledProperty<double> FontSizeProperty =
            TextElement.FontSizeProperty.AddOwner<WorldPartitionMapView>();

        public static readonly StyledProperty<FontFamily> FontFamilyProperty =
            TextElement.FontFamilyProperty.AddOwner<WorldPartitionMapView>();

        private const double MinGridSpacingPx = 10;
        private const double CellLabelMinPx = 44;
        private const double EntityRadiusPx = 3;

        private const double SectorLabelMinPx = 56;

        private WorldMapState? _subscribed;
        private MapImageOverlay? _bitmapSource; // _bitmap を作った元(参照同一なら使い回す)
        private WriteableBitmap? _bitmap;

        static WorldPartitionMapView()
        {
            AffectsRender<WorldPartitionMapView>(
                StateProperty, BackgroundProperty, GridLineBrushProperty, GridMajorLineBrushProperty,
                AxisXBrushProperty, AxisZBrushProperty, LabelBrushProperty, LoadedFillBrushProperty, LoadedBorderBrushProperty,
                SelectionFillBrushProperty, SelectionBorderBrushProperty, EntityBrushProperty, EntityFootprintBrushProperty,
                EntitySelectedBrushProperty, FontSizeProperty, FontFamilyProperty);
            StateProperty.Changed.AddClassHandler<WorldPartitionMapView>((v, _) => v.OnStateChanged());
            FocusableProperty.OverrideDefaultValue<WorldPartitionMapView>(true);
        }

        public WorldPartitionMapView()
        {
            ClipToBounds = true;
            Cursor = new Cursor(StandardCursorType.Cross);
        }

        public WorldMapState? State { get => GetValue(StateProperty); set => SetValue(StateProperty, value); }
        public IBrush? Background { get => GetValue(BackgroundProperty); set => SetValue(BackgroundProperty, value); }
        public IBrush? GridLineBrush { get => GetValue(GridLineBrushProperty); set => SetValue(GridLineBrushProperty, value); }
        public IBrush? GridMajorLineBrush { get => GetValue(GridMajorLineBrushProperty); set => SetValue(GridMajorLineBrushProperty, value); }
        public IBrush? AxisXBrush { get => GetValue(AxisXBrushProperty); set => SetValue(AxisXBrushProperty, value); }
        public IBrush? AxisZBrush { get => GetValue(AxisZBrushProperty); set => SetValue(AxisZBrushProperty, value); }
        public IBrush? LabelBrush { get => GetValue(LabelBrushProperty); set => SetValue(LabelBrushProperty, value); }
        public IBrush? LoadedFillBrush { get => GetValue(LoadedFillBrushProperty); set => SetValue(LoadedFillBrushProperty, value); }
        public IBrush? LoadedBorderBrush { get => GetValue(LoadedBorderBrushProperty); set => SetValue(LoadedBorderBrushProperty, value); }
        public IBrush? SelectionFillBrush { get => GetValue(SelectionFillBrushProperty); set => SetValue(SelectionFillBrushProperty, value); }
        public IBrush? SelectionBorderBrush { get => GetValue(SelectionBorderBrushProperty); set => SetValue(SelectionBorderBrushProperty, value); }
        public IBrush? EntityBrush { get => GetValue(EntityBrushProperty); set => SetValue(EntityBrushProperty, value); }
        public IBrush? EntityFootprintBrush { get => GetValue(EntityFootprintBrushProperty); set => SetValue(EntityFootprintBrushProperty, value); }
        public IBrush? EntitySelectedBrush { get => GetValue(EntitySelectedBrushProperty); set => SetValue(EntitySelectedBrushProperty, value); }
        public double FontSize { get => GetValue(FontSizeProperty); set => SetValue(FontSizeProperty, value); }
        public FontFamily FontFamily { get => GetValue(FontFamilyProperty); set => SetValue(FontFamilyProperty, value); }

        private void OnStateChanged()
        {
            if (_subscribed != null)
            {
                _subscribed.Invalidated -= InvalidateVisual;
            }
            _subscribed = State;
            if (_subscribed != null)
            {
                _subscribed.Invalidated += InvalidateVisual;
                _subscribed.Camera.SetViewSize(Bounds.Width, Bounds.Height);
            }
        }

        protected override void OnSizeChanged(SizeChangedEventArgs e)
        {
            base.OnSizeChanged(e);
            State?.Camera.SetViewSize(e.NewSize.Width, e.NewSize.Height);
        }

        // ---- 入力 ----

        private static MapModifiers ModifiersOf(KeyModifiers keys)
        {
            MapModifiers m = MapModifiers.None;
            if ((keys & KeyModifiers.Shift) != 0) m |= MapModifiers.Shift;
            if ((keys & KeyModifiers.Control) != 0) m |= MapModifiers.Ctrl;
            if ((keys & KeyModifiers.Alt) != 0) m |= MapModifiers.Alt;
            return m;
        }

        protected override void OnPointerPressed(PointerPressedEventArgs e)
        {
            base.OnPointerPressed(e);
            if (State is not { } state)
            {
                return;
            }
            Focus();
            PointerPoint p = e.GetCurrentPoint(this);
            MapButton? button = p.Properties.IsLeftButtonPressed ? MapButton.Left
                : p.Properties.IsMiddleButtonPressed ? MapButton.Middle
                : p.Properties.IsRightButtonPressed ? MapButton.Right
                : null;
            if (button is not { } b)
            {
                return;
            }
            state.PointerDown(p.Position.X, p.Position.Y, b, ModifiersOf(e.KeyModifiers));
            e.Pointer.Capture(this);
            e.Handled = true;
        }

        protected override void OnPointerMoved(PointerEventArgs e)
        {
            base.OnPointerMoved(e);
            if (State is not { } state)
            {
                return;
            }
            Point pos = e.GetPosition(this);
            state.PointerMove(pos.X, pos.Y, ModifiersOf(e.KeyModifiers));
        }

        protected override void OnPointerReleased(PointerReleasedEventArgs e)
        {
            base.OnPointerReleased(e);
            if (State is not { } state)
            {
                return;
            }
            Point pos = e.GetPosition(this);
            MapButton button = e.InitialPressMouseButton switch
            {
                MouseButton.Middle => MapButton.Middle,
                MouseButton.Right => MapButton.Right,
                _ => MapButton.Left,
            };
            state.PointerUp(pos.X, pos.Y, button, ModifiersOf(e.KeyModifiers));
            if (ReferenceEquals(e.Pointer.Captured, this))
            {
                e.Pointer.Capture(null);
            }
            e.Handled = true;
        }

        protected override void OnPointerExited(PointerEventArgs e)
        {
            base.OnPointerExited(e);
            State?.PointerLeft();
        }

        protected override void OnPointerWheelChanged(PointerWheelEventArgs e)
        {
            base.OnPointerWheelChanged(e);
            if (State is not { } state)
            {
                return;
            }
            Point pos = e.GetPosition(this);
            state.Wheel(pos.X, pos.Y, e.Delta.Y);
            e.Handled = true;
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            base.OnKeyDown(e);
            if (State is not { } state || e.KeyModifiers != KeyModifiers.None)
            {
                return;
            }
            switch (e.Key)
            {
                case Key.L: state.LoadSelectedCells(); e.Handled = true; break;
                case Key.U: state.UnloadSelectedCells(); e.Handled = true; break;
                case Key.Escape: state.ClearCellSelection(); e.Handled = true; break;
                case Key.F: state.FitToContent(); e.Handled = true; break;
            }
        }

        // ---- 描画 ----

        public override void Render(DrawingContext context)
        {
            base.Render(context);
            Rect bounds = new(Bounds.Size);
            if (Background is { } bg)
            {
                context.FillRectangle(bg, bounds);
            }
            if (State is not { } state || bounds.Width <= 0 || bounds.Height <= 0)
            {
                return;
            }
            MapCamera cam = state.Camera;
            WorldPartitionGrid grid = state.Grid;

            DrawLoadedRegions(context, state, cam, grid);
            DrawOverlays(context, state, cam);
            DrawGrid(context, cam, grid);
            DrawEntities(context, state, cam);
            DrawSectorLabels(context, state, cam);
            DrawCellSelection(context, state, cam, grid);
            DrawMarquee(context, state, cam, grid);
        }

        private Rect ScreenRect(MapCamera cam, double x0, double z0, double x1, double z1)
        {
            (double sx0, double sy0) = cam.WorldToScreen(x0, z0);
            (double sx1, double sy1) = cam.WorldToScreen(x1, z1);
            return new Rect(new Point(Math.Min(sx0, sx1), Math.Min(sy0, sy1)), new Point(Math.Max(sx0, sx1), Math.Max(sy0, sy1)));
        }

        /// <summary>ヒートマップ画像とバジェット地図のセクタ着色(グリッドより下)。</summary>
        private void DrawOverlays(DrawingContext context, WorldMapState state, MapCamera cam)
        {
            Rect view = new(Bounds.Size);
            if (state.ImageOverlay is { } image && image.Width > 0 && image.Height > 0 && image.Rgba.Length >= image.Width * image.Height * 4)
            {
                WriteableBitmap bitmap = BitmapFor(image);
                Rect r = ScreenRect(cam, image.X0, image.Z0, image.X1, image.Z1);
                if (r.Intersects(view))
                {
                    // 行 0 = Z0 側。画面で Z0 が下に来るカメラなら縦に反転して貼る。
                    bool flipY = cam.WorldToScreen(0, image.Z0).Y > cam.WorldToScreen(0, image.Z1).Y;
                    var source = new Rect(0, 0, image.Width, image.Height);
                    if (flipY)
                    {
                        using (context.PushTransform(new Matrix(1, 0, 0, -1, 0, r.Top + r.Bottom)))
                        {
                            context.DrawImage(bitmap, source, r);
                        }
                    }
                    else
                    {
                        context.DrawImage(bitmap, source, r);
                    }
                }
            }
            if (state.SectorOverlay is { } sectors)
            {
                uint max = sectors.MaxValue;
                var warnPen = new Pen(new SolidColorBrush(Color.Parse("#FFFF4040")), 2);
                for (int sz = 0; sz < sectors.SectorsZ; sz++)
                {
                    for (int sx = 0; sx < sectors.SectorsX; sx++)
                    {
                        int index = sz * sectors.SectorsX + sx;
                        double x0 = sectors.OriginX + sx * sectors.SectorMeters, z0 = sectors.OriginZ + sz * sectors.SectorMeters;
                        Rect r = ScreenRect(cam, x0, z0, x0 + sectors.SectorMeters, z0 + sectors.SectorMeters);
                        if (!r.Intersects(view))
                        {
                            continue;
                        }
                        uint argb = MapOverlayColors.SectorArgb(index < sectors.Values.Length ? sectors.Values[index] : 0, max);
                        if (argb != 0)
                        {
                            context.FillRectangle(new SolidColorBrush(Color.FromUInt32(argb)), r);
                        }
                        if (index < sectors.Warn.Length && sectors.Warn[index])
                        {
                            context.DrawRectangle(warnPen, r.Deflate(1));
                        }
                    }
                }
            }
        }

        /// <summary>バジェット地図のセクタ内ラベル(セクタが十分大きいときだけ。配置物より上)。</summary>
        private void DrawSectorLabels(DrawingContext context, WorldMapState state, MapCamera cam)
        {
            if (state.SectorOverlay is not { } sectors || sectors.SectorMeters * cam.Scale < SectorLabelMinPx)
            {
                return;
            }
            Rect view = new(Bounds.Size);
            var typeface = new Typeface(FontFamily);
            double fontSize = Math.Max(8, Math.Min(FontSize, 11));
            IBrush brush = Brushes.White;
            for (int sz = 0; sz < sectors.SectorsZ; sz++)
            {
                for (int sx = 0; sx < sectors.SectorsX; sx++)
                {
                    int index = sz * sectors.SectorsX + sx;
                    if (index >= sectors.Labels.Length || sectors.Labels[index] is not { } label)
                    {
                        continue;
                    }
                    double x0 = sectors.OriginX + sx * sectors.SectorMeters, z0 = sectors.OriginZ + sz * sectors.SectorMeters;
                    Rect r = ScreenRect(cam, x0, z0, x0 + sectors.SectorMeters, z0 + sectors.SectorMeters);
                    if (!r.Intersects(view))
                    {
                        continue;
                    }
                    var text = new FormattedText(label, CultureInfo.InvariantCulture, FlowDirection.LeftToRight, typeface, fontSize, brush);
                    context.DrawText(text, new Point(r.X + 4, r.Y + 4));
                }
            }
        }

        private WriteableBitmap BitmapFor(MapImageOverlay image)
        {
            if (_bitmap != null && ReferenceEquals(_bitmapSource, image))
            {
                return _bitmap;
            }
            _bitmap?.Dispose();
            var bitmap = new WriteableBitmap(new PixelSize(image.Width, image.Height), new Vector(96, 96), PixelFormat.Rgba8888, AlphaFormat.Unpremul);
            using (ILockedFramebuffer frame = bitmap.Lock())
            {
                for (int y = 0; y < image.Height; y++)
                {
                    System.Runtime.InteropServices.Marshal.Copy(image.Rgba, y * image.Width * 4, frame.Address + y * frame.RowBytes, image.Width * 4);
                }
            }
            _bitmap = bitmap;
            _bitmapSource = image;
            return bitmap;
        }

        private void DrawLoadedRegions(DrawingContext context, WorldMapState state, MapCamera cam, WorldPartitionGrid grid)
        {
            IBrush? fill = LoadedFillBrush;
            Pen? border = LoadedBorderBrush is { } b ? new Pen(b, 1) : null;
            foreach (CellRect region in state.Regions.Regions)
            {
                (double x0, double z0, double x1, double z1) = grid.WorldBounds(region);
                Rect r = ScreenRect(cam, x0, z0, x1, z1);
                if (!r.Intersects(new Rect(Bounds.Size)))
                {
                    continue;
                }
                if (fill != null)
                {
                    context.FillRectangle(fill, r);
                }
                if (border != null)
                {
                    context.DrawRectangle(border, Snap(r));
                }
            }
        }

        private void DrawGrid(DrawingContext context, MapCamera cam, WorldPartitionGrid grid)
        {
            double cellPx = grid.CellSize * cam.Scale;
            // 細かすぎるときはセルを 2^n 個まとめて引く(ラベルは 1 セル幅が十分なときだけ)。
            int stride = 1;
            while (cellPx * stride < MinGridSpacingPx && stride < 1 << 20)
            {
                stride <<= 1;
            }
            double step = grid.CellSize * stride;
            (double minX, double minZ, double maxX, double maxZ) = cam.VisibleWorld();

            Pen? minor = GridLineBrush is { } gb ? new Pen(gb, 1) : null;
            Pen? major = GridMajorLineBrush is { } mb ? new Pen(mb, 1) : null;
            double h = Bounds.Height, w = Bounds.Width;

            long i0 = (long)Math.Floor((minX - grid.OriginX) / step);
            long i1 = (long)Math.Ceiling((maxX - grid.OriginX) / step);
            for (long i = i0; i <= i1; i++)
            {
                double wx = grid.OriginX + i * step;
                double sx = Math.Round(cam.WorldToScreen(wx, 0).X) + 0.5;
                Pen? pen = (i * stride) % 8 == 0 ? major ?? minor : minor;
                if (pen != null)
                {
                    context.DrawLine(pen, new Point(sx, 0), new Point(sx, h));
                }
            }
            long j0 = (long)Math.Floor((minZ - grid.OriginZ) / step);
            long j1 = (long)Math.Ceiling((maxZ - grid.OriginZ) / step);
            for (long j = j0; j <= j1; j++)
            {
                double wz = grid.OriginZ + j * step;
                double sy = Math.Round(cam.WorldToScreen(0, wz).Y) + 0.5;
                Pen? pen = (j * stride) % 8 == 0 ? major ?? minor : minor;
                if (pen != null)
                {
                    context.DrawLine(pen, new Point(0, sy), new Point(w, sy));
                }
            }

            // 原点を通る軸(X = 赤 / Z = 青)。
            if (AxisZBrush is { } az)
            {
                double sx = Math.Round(cam.WorldToScreen(grid.OriginX, 0).X) + 0.5;
                context.DrawLine(new Pen(az, 1), new Point(sx, 0), new Point(sx, h));
            }
            if (AxisXBrush is { } ax)
            {
                double sy = Math.Round(cam.WorldToScreen(0, grid.OriginZ).Y) + 0.5;
                context.DrawLine(new Pen(ax, 1), new Point(0, sy), new Point(w, sy));
            }

            // セル座標ラベル(十分な大きさのときだけ)。
            if (stride == 1 && cellPx >= CellLabelMinPx && LabelBrush is { } lb)
            {
                var typeface = new Typeface(FontFamily);
                double fontSize = Math.Max(8, Math.Min(FontSize, 12));
                int cx0 = grid.CellX(minX), cx1 = grid.CellX(maxX);
                int cz0 = grid.CellZ(minZ), cz1 = grid.CellZ(maxZ);
                for (int cx = cx0; cx <= cx1; cx++)
                {
                    for (int cz = cz0; cz <= cz1; cz++)
                    {
                        (double sx, double sy) = cam.WorldToScreen(grid.CellMinX(cx), grid.CellMinZ(cz));
                        var text = new FormattedText($"{cx}, {cz}", CultureInfo.InvariantCulture, FlowDirection.LeftToRight,
                            typeface, fontSize, lb);
                        context.DrawText(text, new Point(sx + 3, sy + 2));
                    }
                }
            }
        }

        private void DrawEntities(DrawingContext context, WorldMapState state, MapCamera cam)
        {
            Rect view = new(Bounds.Size);
            Pen? footprint = EntityFootprintBrush is { } fb ? new Pen(fb, 1) : null;
            IBrush? normal = EntityBrush;
            IBrush? selected = EntitySelectedBrush;
            Pen? selectedPen = selected != null ? new Pen(selected, 1.5) : null;

            foreach (EntityMapItem item in state.Items)
            {
                bool isSelected = state.IsSelected(item.Id);
                if (item.HasFootprint)
                {
                    Rect r = ScreenRect(cam, item.MinX, item.MinZ, item.MaxX, item.MaxZ);
                    if (r.Intersects(view) && r.Width >= 2 && r.Height >= 2)
                    {
                        Pen? pen = isSelected ? selectedPen ?? footprint : footprint;
                        if (pen != null)
                        {
                            context.DrawRectangle(pen, Snap(r));
                        }
                    }
                }
                (double sx, double sy) = cam.WorldToScreen(item.X, item.Z);
                if (sx < -EntityRadiusPx || sy < -EntityRadiusPx || sx > view.Width + EntityRadiusPx || sy > view.Height + EntityRadiusPx)
                {
                    continue;
                }
                IBrush? brush = isSelected ? selected ?? normal : normal;
                if (brush != null)
                {
                    double radius = isSelected ? EntityRadiusPx + 1.5 : EntityRadiusPx;
                    context.DrawEllipse(brush, null, new Point(sx, sy), radius, radius);
                }
            }
        }

        private void DrawCellSelection(DrawingContext context, WorldMapState state, MapCamera cam, WorldPartitionGrid grid)
        {
            if (state.SelectedCells is not { } cells)
            {
                return;
            }
            (double x0, double z0, double x1, double z1) = grid.WorldBounds(cells);
            Rect r = ScreenRect(cam, x0, z0, x1, z1);
            if (SelectionFillBrush is { } fill)
            {
                context.FillRectangle(fill, r);
            }
            if (SelectionBorderBrush is { } border)
            {
                context.DrawRectangle(new Pen(border, 1.5), Snap(r));
            }
        }

        private void DrawMarquee(DrawingContext context, WorldMapState state, MapCamera cam, WorldPartitionGrid grid)
        {
            if (!state.IsMarqueeDragging)
            {
                return;
            }
            (double x0, double z0, double x1, double z1) = state.Marquee;
            // スナップ先のセル矩形をうっすら出し、生のドラッグ矩形を破線で重ねる。
            CellRect cells = grid.CellsCovering(x0, z0, x1, z1);
            (double cx0, double cz0, double cx1, double cz1) = grid.WorldBounds(cells);
            Rect snapped = ScreenRect(cam, cx0, cz0, cx1, cz1);
            if (SelectionFillBrush is { } fill)
            {
                context.FillRectangle(fill, snapped);
            }
            if (SelectionBorderBrush is { } border)
            {
                context.DrawRectangle(new Pen(border, 1), Snap(snapped));
                var dashed = new Pen(border, 1, new DashStyle(new double[] { 4, 3 }, 0));
                context.DrawRectangle(dashed, Snap(ScreenRect(cam, x0, z0, x1, z1)));
            }
        }

        private static Rect Snap(Rect r) =>
            new(Math.Round(r.X) + 0.5, Math.Round(r.Y) + 0.5, Math.Max(0, Math.Round(r.Width) - 1), Math.Max(0, Math.Round(r.Height) - 1));
    }
}
