using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using Avalonia.Media;
using ZenEditor.Mathematics;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 円形 HSV をメインに、RGBA(線形 0-1)/ HSV / Hex(sRGB)を連動表示・編集する ColorPicker。
    /// 画面スポイト付き(Windows)。公開値は <see cref="Color"/>(<see cref="LinearColor"/>)。
    ///
    /// 状態はすべてコントロール自身の StyledProperty で持つ(再利用コントロールなので DataContext は
    /// 使わない = 利用側が置いた {Binding} を横取りしない)。真値は線形 RGBA。HSV は sRGB から導出だが
    /// それ自体も保持する(彩度 0 でも色相が飛ばない)。どれを編集しても他が連動する(再入は
    /// <see cref="_updating"/> で防止)。
    /// </summary>
    public partial class ColorPicker : UserControl
    {
        /// <summary>選択中の色(線形 RGBA 0-1)。双方向バインド可能。</summary>
        public static readonly StyledProperty<LinearColor> ColorProperty =
            AvaloniaProperty.Register<ColorPicker, LinearColor>(
                nameof(Color), LinearColor.White, defaultBindingMode: Avalonia.Data.BindingMode.TwoWay);

        // ---- 線形 RGBA(0-1)。表示・編集はこの値。 ----
        public static readonly StyledProperty<float> RProperty =
            AvaloniaProperty.Register<ColorPicker, float>(nameof(R), 1f);
        public static readonly StyledProperty<float> GProperty =
            AvaloniaProperty.Register<ColorPicker, float>(nameof(G), 1f);
        public static readonly StyledProperty<float> BProperty =
            AvaloniaProperty.Register<ColorPicker, float>(nameof(B), 1f);
        public static readonly StyledProperty<float> AProperty =
            AvaloniaProperty.Register<ColorPicker, float>(nameof(A), 1f);

        // ---- HSV(H:0-360, S/V:0-1)。 ----
        public static readonly StyledProperty<double> HueProperty =
            AvaloniaProperty.Register<ColorPicker, double>(nameof(Hue));
        public static readonly StyledProperty<double> SatProperty =
            AvaloniaProperty.Register<ColorPicker, double>(nameof(Sat));
        public static readonly StyledProperty<double> ValProperty =
            AvaloniaProperty.Register<ColorPicker, double>(nameof(Val), 1.0);

        // ---- Hex(sRGB)/ スウォッチ(sRGB 表示色)。 ----
        public static readonly StyledProperty<string> HexProperty =
            AvaloniaProperty.Register<ColorPicker, string>(nameof(Hex), "#FFFFFF");
        public static readonly StyledProperty<IBrush> SwatchProperty =
            AvaloniaProperty.Register<ColorPicker, IBrush>(nameof(Swatch), Brushes.White);
        public static readonly StyledProperty<Avalonia.Media.Color> SwatchColorProperty =
            AvaloniaProperty.Register<ColorPicker, Avalonia.Media.Color>(nameof(SwatchColor), Colors.White);

        // ---- 編集前の色(Old/New 比較用)。ホストが編集開始時に設定する。 ----
        public static readonly StyledProperty<LinearColor> OldColorProperty =
            AvaloniaProperty.Register<ColorPicker, LinearColor>(nameof(OldColor), LinearColor.White);
        public static readonly StyledProperty<Avalonia.Media.Color> OldSwatchColorProperty =
            AvaloniaProperty.Register<ColorPicker, Avalonia.Media.Color>(nameof(OldSwatchColor), Colors.White);

        private bool _updating;

        public ColorPicker()
        {
            InitializeComponent();
            this.FindControl<Button>("EyedropperButton")!.Click += async (_, _) => await PickFromScreenAsync();
            // Old スウォッチをクリックで編集前の色へ戻す。
            this.FindControl<ColorSwatch>("OldSwatchControl")!.PointerPressed += (_, e) =>
            {
                LinearColor c = OldColor;
                SetLinear(c.R, c.G, c.B, c.A);
                e.Handled = true;
            };

            // 初期値から派生(HSV/Hex/Swatch)を導出。
            SetLinear(Color.R, Color.G, Color.B, Color.A);
        }

        public LinearColor Color
        {
            get => GetValue(ColorProperty);
            set => SetValue(ColorProperty, value);
        }

        public float R { get => GetValue(RProperty); set => SetValue(RProperty, value); }
        public float G { get => GetValue(GProperty); set => SetValue(GProperty, value); }
        public float B { get => GetValue(BProperty); set => SetValue(BProperty, value); }
        public float A { get => GetValue(AProperty); set => SetValue(AProperty, value); }

        public double Hue { get => GetValue(HueProperty); set => SetValue(HueProperty, value); }
        public double Sat { get => GetValue(SatProperty); set => SetValue(SatProperty, value); }
        public double Val { get => GetValue(ValProperty); set => SetValue(ValProperty, value); }

        public string Hex { get => GetValue(HexProperty); set => SetValue(HexProperty, value); }
        public IBrush Swatch { get => GetValue(SwatchProperty); set => SetValue(SwatchProperty, value); }
        public Avalonia.Media.Color SwatchColor { get => GetValue(SwatchColorProperty); set => SetValue(SwatchColorProperty, value); }

        /// <summary>編集前の色。Old スウォッチに表示され、クリックでこの色へ戻る。</summary>
        public LinearColor OldColor { get => GetValue(OldColorProperty); set => SetValue(OldColorProperty, value); }
        public Avalonia.Media.Color OldSwatchColor { get => GetValue(OldSwatchColorProperty); set => SetValue(OldSwatchColorProperty, value); }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == OldColorProperty)
            {
                LinearColor o = OldColor;
                SetCurrentValue(OldSwatchColorProperty, ToSwatchColor(o.R, o.G, o.B, o.A));
                return;
            }
            if (_updating)
            {
                return; // 連動更新中の再入は無視(値は一括で整合させる)
            }
            if (change.Property == ColorProperty)
            {
                LinearColor c = Color;
                SetLinear(c.R, c.G, c.B, c.A);
            }
            else if (change.Property == RProperty || change.Property == GProperty
                || change.Property == BProperty || change.Property == AProperty)
            {
                Edit(() => SyncFromLinear(updateHsv: true));
            }
            else if (change.Property == HueProperty || change.Property == SatProperty
                || change.Property == ValProperty)
            {
                Edit(ApplyHsv);
            }
            else if (change.Property == HexProperty)
            {
                Edit(ApplyHex);
            }
        }

        /// <summary>線形色を一括設定(外部 Color 変更・スポイト)。派生値をすべて更新する。</summary>
        private void SetLinear(float r, float g, float b, float a) => Edit(() =>
        {
            SetCurrentValue(RProperty, r);
            SetCurrentValue(GProperty, g);
            SetCurrentValue(BProperty, b);
            SetCurrentValue(AProperty, a);
            SyncFromLinear(updateHsv: true);
        });

        private void Edit(Action action)
        {
            if (_updating)
            {
                return;
            }
            _updating = true;
            try { action(); }
            finally { _updating = false; }
        }

        // 内部書き込みは SetCurrentValue(利用側が張ったバインディングを上書きで壊さない)。
        private void SyncFromLinear(bool updateHsv)
        {
            float sr = ColorMath.LinearToSrgb(R), sg = ColorMath.LinearToSrgb(G), sb = ColorMath.LinearToSrgb(B);
            if (updateHsv)
            {
                (double h, double s, double v) = ColorMath.RgbToHsv(sr, sg, sb);
                SetCurrentValue(HueProperty, h);
                SetCurrentValue(SatProperty, s);
                SetCurrentValue(ValProperty, v);
            }
            byte br = ColorMath.ToByte(sr), bg = ColorMath.ToByte(sg), bb = ColorMath.ToByte(sb), ba = ColorMath.ToByte(A);
            SetCurrentValue(HexProperty, ColorMath.ToHex(br, bg, bb, ba));
            SetCurrentValue(SwatchProperty, new SolidColorBrush(Avalonia.Media.Color.FromArgb(ba, br, bg, bb)));
            SetCurrentValue(SwatchColorProperty, Avalonia.Media.Color.FromArgb(ba, br, bg, bb));
            SetCurrentValue(ColorProperty, new LinearColor(R, G, B, A));
            UpdateTrackGradients();
        }

        private static Avalonia.Media.Color ToSwatchColor(float r, float g, float b, float a) =>
            Avalonia.Media.Color.FromArgb(
                ColorMath.ToByte(a),
                ColorMath.ToByte(ColorMath.LinearToSrgb(r)),
                ColorMath.ToByte(ColorMath.LinearToSrgb(g)),
                ColorMath.ToByte(ColorMath.LinearToSrgb(b)));

        /// <summary>
        /// 各帯スライダの背景を「その軸を 0→最大 に動かしたとき得られる色」で塗り直す。
        /// 線形チャンネルの帯はガンマで曲がるので、2 点でなく複数点をサンプルして敷く。
        /// </summary>
        private void UpdateTrackGradients()
        {
            Avalonia.Media.Color srgb = SwatchColor;
            float r = R, g = G, b = B;
            double h = Hue, s = Sat, v = Val;

            SetTrack("RBar", t => ToSwatchColor((float)t, g, b, 1f));
            SetTrack("GBar", t => ToSwatchColor(r, (float)t, b, 1f));
            SetTrack("BBar", t => ToSwatchColor(r, g, (float)t, 1f));
            SetTrack("ABar", t => Avalonia.Media.Color.FromArgb((byte)Math.Round(t * 255.0), srgb.R, srgb.G, srgb.B));
            SetTrack("HBar", t => HsvColor(t * 360.0, 1.0, 1.0));
            SetTrack("SBar", t => HsvColor(h, t, v));
            SetTrack("VBar", t => HsvColor(h, s, t));
            SetTrack("WheelSBar", t => HsvColor(h, t, v), vertical: true);
            SetTrack("WheelVBar", t => HsvColor(h, s, t), vertical: true);
        }

        private static Avalonia.Media.Color HsvColor(double h, double s, double v)
        {
            (double sr, double sg, double sb) = ColorMath.HsvToRgb(h, s, v);
            return Avalonia.Media.Color.FromRgb(ColorMath.ToByte(sr), ColorMath.ToByte(sg), ColorMath.ToByte(sb));
        }

        private void SetTrack(string name, Func<double, Avalonia.Media.Color> sample, bool vertical = false)
        {
            if (this.FindControl<ColorGradientSlider>(name) is not { } bar)
            {
                return;
            }
            const int stops = 12;
            var gradient = new GradientStops();
            for (int i = 0; i <= stops; i++)
            {
                double t = i / (double)stops;
                gradient.Add(new GradientStop(sample(t), t));
            }
            bar.TrackBrush = new LinearGradientBrush
            {
                GradientStops = gradient,
                // 縦帯は下=0 / 上=最大(つまみの向きと揃える)。
                StartPoint = vertical
                    ? new RelativePoint(0.5, 1, RelativeUnit.Relative)
                    : new RelativePoint(0, 0.5, RelativeUnit.Relative),
                EndPoint = vertical
                    ? new RelativePoint(0.5, 0, RelativeUnit.Relative)
                    : new RelativePoint(1, 0.5, RelativeUnit.Relative),
            };
        }

        private void ApplyHsv()
        {
            (double sr, double sg, double sb) = ColorMath.HsvToRgb(Hue, Sat, Val);
            SetCurrentValue(RProperty, ColorMath.SrgbToLinear((float)sr));
            SetCurrentValue(GProperty, ColorMath.SrgbToLinear((float)sg));
            SetCurrentValue(BProperty, ColorMath.SrgbToLinear((float)sb));
            SyncFromLinear(updateHsv: false);
        }

        private void ApplyHex()
        {
            if (ColorMath.TryParseHex(Hex, out byte r, out byte g, out byte b, out byte a))
            {
                SetCurrentValue(RProperty, ColorMath.SrgbToLinear(r / 255f));
                SetCurrentValue(GProperty, ColorMath.SrgbToLinear(g / 255f));
                SetCurrentValue(BProperty, ColorMath.SrgbToLinear(b / 255f));
                SetCurrentValue(AProperty, a / 255f);
                SyncFromLinear(updateHsv: true);
            }
        }

        private async System.Threading.Tasks.Task PickFromScreenAsync()
        {
            (byte R, byte G, byte B)? picked = await ScreenColorPicker.PickAsync();
            if (picked is { } c)
            {
                SetLinear(
                    ColorMath.SrgbToLinear(c.R / 255f),
                    ColorMath.SrgbToLinear(c.G / 255f),
                    ColorMath.SrgbToLinear(c.B / 255f),
                    A);
            }
        }

        private void InitializeComponent() => AvaloniaXamlLoader.Load(this);
    }
}
