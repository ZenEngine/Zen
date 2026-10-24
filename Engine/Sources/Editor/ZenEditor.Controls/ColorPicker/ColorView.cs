using System;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Markup.Xaml;
using Avalonia.Media;
using Avalonia.Styling;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 全面パネル型のカラーピッカー(Avalonia 公式の ColorView / UE の SColorPicker 相当)。
    /// 円形 HSV をメインに、RGBA(線形 0-1)/ HSV / Hex(sRGB・Linear の 2 欄)を連動表示・編集する。
    /// lookless な TemplatedControl で、既定テーマは <c>Themes/ColorView.axaml</c>(ホストは <see cref="StyledElement.Theme"/> で差し替え可)。
    ///
    /// 公開 API は <see cref="Color"/>(真値・線形 RGBA)/ <see cref="OldColor"/> / <see cref="IsAlphaEnabled"/> /
    /// <see cref="IsSrgbPreview"/> / <see cref="ScreenColorProvider"/> だけ。R/G/B/A・HSV・Hex 等の編集用の派生値は internal
    /// (テンプレートの結線用)で、外からは <see cref="Color"/> の読み書きだけで足りるようにする。
    ///
    /// 導出規則(UE の FLinearColor と同じ):
    ///  - HSV は**線形 RGB から**直接導出する(LinearRGBToHSV)。線形 (0.75, 0.25, 0.5) → H=330, S=2/3, V=0.75。
    ///    HSV 自体も保持する(彩度 0 でも色相が飛ばない)。
    ///  - Hex sRGB = 線形→sRGB 符号化した 8bit の RRGGBBAA、Hex Linear = 線形 float×255 の RRGGBBAA。どちらも '#' 無し・
    ///    アルファ省略なし。
    ///  - 表示(スウォッチ・ホイール・帯)は <see cref="IsSrgbPreview"/> に従って描く: ON なら sRGB 符号化、OFF なら
    ///    線形値をそのまま 8bit にして見せる(UE の sRGB Preview チェック)。
    /// どれを編集しても他が連動する(再入は <see cref="_updating"/> で防止)。DataContext は使わない(利用側の {Binding} を横取りしない)。
    /// </summary>
    public class ColorView : TemplatedControl
    {
        /// <summary>選択中の色(線形 RGBA 0-1)。双方向バインド可能。</summary>
        public static readonly StyledProperty<RgbaF> ColorProperty =
            AvaloniaProperty.Register<ColorView, RgbaF>(
                nameof(Color), RgbaF.White, defaultBindingMode: Avalonia.Data.BindingMode.TwoWay);

        /// <summary>編集前の色(Old/New 比較用)。ホストが編集開始時に設定する。Old スウォッチのクリックでこの色へ戻る。</summary>
        public static readonly StyledProperty<RgbaF> OldColorProperty =
            AvaloniaProperty.Register<ColorView, RgbaF>(nameof(OldColor), RgbaF.White);

        /// <summary>アルファ行を出すか。</summary>
        /// <summary>
        /// アルファを扱うか(RGBA / RGB の切替。バインド可)。false のとき: A 行を隠し、Hex は RRGGBB(6 桁)、
        /// <see cref="Color"/>.A は常に 1 に正規化(入力の A は捨てる)。
        /// </summary>
        public static readonly StyledProperty<bool> IsAlphaEnabledProperty =
            AvaloniaProperty.Register<ColorView, bool>(nameof(IsAlphaEnabled), true);

        /// <summary>
        /// Old/New スウォッチを sRGB 符号化して見せるか(既定 true)。false なら線形値をそのまま 8bit にして見せる
        /// (UE の「sRGB Preview」チェックと同じ意味。ホイール/帯の描画は常に sRGB)。
        /// </summary>
        public static readonly StyledProperty<bool> IsSrgbPreviewProperty =
            AvaloniaProperty.Register<ColorView, bool>(nameof(IsSrgbPreview), true);

        /// <summary>
        /// 画面スポイトの実装(プラットフォーム依存)。null なら「🖈」ボタンを出さない。
        /// 汎用ウィジェットは Win32 を知らず、ホストが注入する。
        /// </summary>
        public static readonly StyledProperty<IScreenColorProvider?> ScreenColorProviderProperty =
            AvaloniaProperty.Register<ColorView, IScreenColorProvider?>(nameof(ScreenColorProvider));

        // ---- 以下は編集用の派生状態(internal)。テンプレートが結線し、Color と連動する。 ----

        // 線形 RGBA(0-1)。
        internal static readonly StyledProperty<float> RProperty =
            AvaloniaProperty.Register<ColorView, float>(nameof(R), 1f);
        internal static readonly StyledProperty<float> GProperty =
            AvaloniaProperty.Register<ColorView, float>(nameof(G), 1f);
        internal static readonly StyledProperty<float> BProperty =
            AvaloniaProperty.Register<ColorView, float>(nameof(B), 1f);
        internal static readonly StyledProperty<float> AProperty =
            AvaloniaProperty.Register<ColorView, float>(nameof(A), 1f);

        // HSV(H:0-360, S/V:0-1)。線形 RGB から導出。
        internal static readonly StyledProperty<double> HueProperty =
            AvaloniaProperty.Register<ColorView, double>(nameof(Hue));
        internal static readonly StyledProperty<double> SatProperty =
            AvaloniaProperty.Register<ColorView, double>(nameof(Sat));
        internal static readonly StyledProperty<double> ValProperty =
            AvaloniaProperty.Register<ColorView, double>(nameof(Val), 1.0);

        // Hex 2 欄(RRGGBBAA・'#' 無し)。sRGB = 符号化後の 8bit、Linear = 線形 float×255。
        internal static readonly StyledProperty<string> HexSrgbProperty =
            AvaloniaProperty.Register<ColorView, string>(nameof(HexSrgb), "FFFFFFFF");
        internal static readonly StyledProperty<string> HexLinearProperty =
            AvaloniaProperty.Register<ColorView, string>(nameof(HexLinear), "FFFFFFFF");

        // スウォッチ表示色(IsSrgbPreview に従う)。
        internal static readonly StyledProperty<Avalonia.Media.Color> SwatchColorProperty =
            AvaloniaProperty.Register<ColorView, Avalonia.Media.Color>(nameof(SwatchColor), Colors.White);
        internal static readonly StyledProperty<Avalonia.Media.Color> OldSwatchColorProperty =
            AvaloniaProperty.Register<ColorView, Avalonia.Media.Color>(nameof(OldSwatchColor), Colors.White);

        private bool _updating;
        /// <summary>スポイトのプレビュー中(ピッカー内の表示だけ更新し、<see cref="Color"/>=外部へは流さない)。</summary>
        private bool _previewing;

        // テンプレート部品(帯スライダの背景を塗り直すため)。テンプレート未適用(ヘッドレス等)では null。
        private ColorGradientSlider? _rBar, _gBar, _bBar, _aBar, _hBar, _sBar, _vBar, _wheelSBar, _wheelVBar;
        private ColorSwatch? _oldSwatch;
        private Button? _eyedropper;

        public ColorView()
        {
            // 既定テーマは自分で持つ(ホスト App のリソース登録に依存しない = ヘッドレスや他アプリでも動く)。
            // SetCurrentValue なのでスタイル/利用側の Theme 指定があればそちらが勝つ。
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
            // 初期値から派生(HSV/Hex/Swatch)を導出。
            SetLinear(Color);
        }

        /// <summary><c>Themes/ColorView.axaml</c> の ControlTheme(遅延ロード・共有)。</summary>
        public static ControlTheme DefaultTheme => ControlResources.LoadTheme(typeof(ColorView), nameof(ColorView));

        public RgbaF Color
        {
            get => GetValue(ColorProperty);
            set => SetValue(ColorProperty, value);
        }

        public RgbaF OldColor
        {
            get => GetValue(OldColorProperty);
            set => SetValue(OldColorProperty, value);
        }

        public bool IsAlphaEnabled
        {
            get => GetValue(IsAlphaEnabledProperty);
            set => SetValue(IsAlphaEnabledProperty, value);
        }

        public bool IsSrgbPreview
        {
            get => GetValue(IsSrgbPreviewProperty);
            set => SetValue(IsSrgbPreviewProperty, value);
        }

        public IScreenColorProvider? ScreenColorProvider
        {
            get => GetValue(ScreenColorProviderProperty);
            set => SetValue(ScreenColorProviderProperty, value);
        }

        internal float R { get => GetValue(RProperty); set => SetValue(RProperty, value); }
        internal float G { get => GetValue(GProperty); set => SetValue(GProperty, value); }
        internal float B { get => GetValue(BProperty); set => SetValue(BProperty, value); }
        internal float A { get => GetValue(AProperty); set => SetValue(AProperty, value); }
        internal double Hue { get => GetValue(HueProperty); set => SetValue(HueProperty, value); }
        internal double Sat { get => GetValue(SatProperty); set => SetValue(SatProperty, value); }
        internal double Val { get => GetValue(ValProperty); set => SetValue(ValProperty, value); }
        internal string HexSrgb { get => GetValue(HexSrgbProperty); set => SetValue(HexSrgbProperty, value); }
        internal string HexLinear { get => GetValue(HexLinearProperty); set => SetValue(HexLinearProperty, value); }
        internal Avalonia.Media.Color SwatchColor { get => GetValue(SwatchColorProperty); set => SetValue(SwatchColorProperty, value); }
        internal Avalonia.Media.Color OldSwatchColor { get => GetValue(OldSwatchColorProperty); set => SetValue(OldSwatchColorProperty, value); }

        protected override void OnApplyTemplate(TemplateAppliedEventArgs e)
        {
            base.OnApplyTemplate(e);
            if (_oldSwatch != null)
            {
                _oldSwatch.PointerPressed -= OnOldSwatchPressed;
            }
            if (_eyedropper != null)
            {
                _eyedropper.Click -= OnEyedropperClick;
            }

            _rBar = e.NameScope.Find<ColorGradientSlider>("PART_RBar");
            _gBar = e.NameScope.Find<ColorGradientSlider>("PART_GBar");
            _bBar = e.NameScope.Find<ColorGradientSlider>("PART_BBar");
            _aBar = e.NameScope.Find<ColorGradientSlider>("PART_ABar");
            _hBar = e.NameScope.Find<ColorGradientSlider>("PART_HBar");
            _sBar = e.NameScope.Find<ColorGradientSlider>("PART_SBar");
            _vBar = e.NameScope.Find<ColorGradientSlider>("PART_VBar");
            _wheelSBar = e.NameScope.Find<ColorGradientSlider>("PART_WheelSBar");
            _wheelVBar = e.NameScope.Find<ColorGradientSlider>("PART_WheelVBar");
            _oldSwatch = e.NameScope.Find<ColorSwatch>("PART_OldSwatch");
            _eyedropper = e.NameScope.Find<Button>("PART_Eyedropper");

            if (_oldSwatch != null)
            {
                _oldSwatch.PointerPressed += OnOldSwatchPressed;
            }
            if (_eyedropper != null)
            {
                _eyedropper.Click += OnEyedropperClick;
                _eyedropper.IsVisible = ScreenColorProvider != null;
            }
            UpdateTrackGradients();
        }

        // Old スウォッチをクリックで編集前の色へ戻す。
        private void OnOldSwatchPressed(object? sender, Avalonia.Input.PointerPressedEventArgs e)
        {
            SetLinear(OldColor);
            e.Handled = true;
        }

        private async void OnEyedropperClick(object? sender, Avalonia.Interactivity.RoutedEventArgs e) =>
            await PickFromScreenAsync();

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == ScreenColorProviderProperty)
            {
                if (_eyedropper != null)
                {
                    _eyedropper.IsVisible = ScreenColorProvider != null;
                }
                return;
            }
            if (change.Property == OldColorProperty)
            {
                SetCurrentValue(OldSwatchColorProperty, ToSwatch(OldColor));
                return;
            }
            if (change.Property == IsAlphaEnabledProperty)
            {
                // RGB のみへ切り替えたら A を 1 に正規化し、Hex の桁数も切り替える。
                SetLinear(new RgbaF(R, G, B, IsAlphaEnabled ? A : 1f));
                return;
            }
            if (change.Property == IsSrgbPreviewProperty)
            {
                // 真値は変わらない。見せ方(スウォッチ・帯・ホイール)だけ切り替える。ホイールはテーマで
                // IsSrgbEncoded を IsSrgbPreview に結んでいるので自動で追従する。
                SetCurrentValue(SwatchColorProperty, ToSwatch(new RgbaF(R, G, B, A)));
                SetCurrentValue(OldSwatchColorProperty, ToSwatch(OldColor));
                UpdateTrackGradients();
                return;
            }
            if (_updating)
            {
                return; // 連動更新中の再入は無視(値は一括で整合させる)
            }
            if (change.Property == ColorProperty)
            {
                SetLinear(Color);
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
            else if (change.Property == HexSrgbProperty)
            {
                Edit(ApplyHexSrgb);
            }
            else if (change.Property == HexLinearProperty)
            {
                Edit(ApplyHexLinear);
            }
        }

        /// <summary>線形色を一括設定(外部 Color 変更・スポイト・Old へ戻す)。派生値をすべて更新する。</summary>
        private void SetLinear(RgbaF c) => Edit(() =>
        {
            SetCurrentValue(RProperty, c.R);
            SetCurrentValue(GProperty, c.G);
            SetCurrentValue(BProperty, c.B);
            SetCurrentValue(AProperty, IsAlphaEnabled ? c.A : 1f);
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

        /// <summary>スウォッチの表示色。<see cref="IsSrgbPreview"/> なら sRGB 符号化、そうでなければ線形値をそのまま 8bit に。</summary>
        private Avalonia.Media.Color ToSwatch(RgbaF c) => IsSrgbPreview
            ? c.ToSrgb()
            : Avalonia.Media.Color.FromArgb(ColorMath.ToByte(c.A), ColorMath.ToByte(c.R), ColorMath.ToByte(c.G), ColorMath.ToByte(c.B));

        // 内部書き込みは SetCurrentValue(利用側が張ったバインディングを上書きで壊さない)。
        private void SyncFromLinear(bool updateHsv)
        {
            float r = R, g = G, b = B, a = IsAlphaEnabled ? A : 1f;
            if (updateHsv)
            {
                // HSV は線形 RGB から直接(UE LinearRGBToHSV と同じ)。
                (double h, double s, double v) = ColorMath.RgbToHsv(r, g, b);
                SetCurrentValue(HueProperty, h);
                SetCurrentValue(SatProperty, s);
                SetCurrentValue(ValProperty, v);
            }
            byte ba = ColorMath.ToByte(a);
            byte sr = ColorMath.ToByte(ColorMath.LinearToSrgb(r)),
                 sg = ColorMath.ToByte(ColorMath.LinearToSrgb(g)),
                 sb = ColorMath.ToByte(ColorMath.LinearToSrgb(b));
            byte lr = ColorMath.ToByte(r), lg = ColorMath.ToByte(g), lb = ColorMath.ToByte(b);
            // Hex sRGB: 符号化後の 8bit。Hex Linear: 線形 float×255。アルファ無効時は RRGGBB(6 桁)。
            SetCurrentValue(HexSrgbProperty, IsAlphaEnabled ? ColorMath.ToHex(sr, sg, sb, ba) : ColorMath.ToHexRgb(sr, sg, sb));
            SetCurrentValue(HexLinearProperty, IsAlphaEnabled ? ColorMath.ToHex(lr, lg, lb, ba) : ColorMath.ToHexRgb(lr, lg, lb));
            var linear = new RgbaF(r, g, b, a);
            SetCurrentValue(SwatchColorProperty, ToSwatch(linear));
            if (!_previewing)
            {
                SetCurrentValue(ColorProperty, linear);	// 確定値。プレビュー中はピッカー内だけ動かす
            }
            UpdateTrackGradients();
        }

        /// <summary>
        /// 各帯スライダの背景を「その軸を 0→最大 に動かしたとき得られる色」で塗り直す(表示は <see cref="IsSrgbPreview"/> に従う)。
        /// 線形チャンネルの帯はガンマで曲がるので、2 点でなく複数点をサンプルして敷く。
        /// </summary>
        private void UpdateTrackGradients()
        {
            Avalonia.Media.Color shown = ToSwatch(new RgbaF(R, G, B, 1f));
            double h = Hue, s = Sat, v = Val;

            // R/G/B の帯はそのチャンネル単独(黒→純色)。他チャンネルを混ぜると「今の色の周辺」は分かるが
            // 帯の意味が読みにくくなるので、Photoshop/Unity と同じ純色表示にする。
            SetTrack(_rBar, t => ToSwatch(new RgbaF((float)t, 0f, 0f, 1f)));
            SetTrack(_gBar, t => ToSwatch(new RgbaF(0f, (float)t, 0f, 1f)));
            SetTrack(_bBar, t => ToSwatch(new RgbaF(0f, 0f, (float)t, 1f)));
            SetTrack(_aBar, t => Avalonia.Media.Color.FromArgb((byte)Math.Round(t * 255.0), shown.R, shown.G, shown.B));
            SetTrack(_hBar, t => HsvColor(t * 360.0, 1.0, 1.0));
            SetTrack(_sBar, t => HsvColor(h, t, v));
            SetTrack(_vBar, t => HsvColor(h, s, t));
            SetTrack(_wheelSBar, t => HsvColor(h, t, v), vertical: true);
            SetTrack(_wheelVBar, t => HsvColor(h, s, t), vertical: true);
        }

        /// <summary>HSV(線形空間)→ 表示色(<see cref="IsSrgbPreview"/> に従う)。</summary>
        private Avalonia.Media.Color HsvColor(double h, double s, double v)
        {
            (double r, double g, double b) = ColorMath.HsvToRgb(h, s, v);
            return ToSwatch(new RgbaF((float)r, (float)g, (float)b, 1f));
        }

        private static void SetTrack(ColorGradientSlider? bar, Func<double, Avalonia.Media.Color> sample, bool vertical = false)
        {
            if (bar == null)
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
            // HSV → 線形 RGB を直接(UE HSVToLinearRGB と同じ)。
            (double r, double g, double b) = ColorMath.HsvToRgb(Hue, Sat, Val);
            SetCurrentValue(RProperty, (float)r);
            SetCurrentValue(GProperty, (float)g);
            SetCurrentValue(BProperty, (float)b);
            SyncFromLinear(updateHsv: false);
        }

        private void ApplyHexSrgb()
        {
            if (ColorMath.TryParseHex(HexSrgb, out byte r, out byte g, out byte b, out byte a))
            {
                SetCurrentValue(RProperty, ColorMath.SrgbToLinear(r / 255f));
                SetCurrentValue(GProperty, ColorMath.SrgbToLinear(g / 255f));
                SetCurrentValue(BProperty, ColorMath.SrgbToLinear(b / 255f));
                SetCurrentValue(AProperty, IsAlphaEnabled ? a / 255f : 1f);
                SyncFromLinear(updateHsv: true);
            }
        }

        private void ApplyHexLinear()
        {
            if (ColorMath.TryParseHex(HexLinear, out byte r, out byte g, out byte b, out byte a))
            {
                SetCurrentValue(RProperty, r / 255f);
                SetCurrentValue(GProperty, g / 255f);
                SetCurrentValue(BProperty, b / 255f);
                SetCurrentValue(AProperty, IsAlphaEnabled ? a / 255f : 1f);
                SyncFromLinear(updateHsv: true);
            }
        }

        private async Task PickFromScreenAsync()
        {
            if (ScreenColorProvider is not { } provider)
            {
                return;
            }
            // ピック中はカーソル下の色をピッカー内だけにリアルタイム反映(Color=外部へは流さない)。
            // クリックで確定(Color を更新)、Esc(null)なら開始前の表示へ戻す。
            RgbaF before = Color;
            float alpha = A;
            void Apply((byte R, byte G, byte B) c) => SetLinear(new RgbaF(
                ColorMath.SrgbToLinear(c.R / 255f),
                ColorMath.SrgbToLinear(c.G / 255f),
                ColorMath.SrgbToLinear(c.B / 255f),
                alpha));
            _previewing = true;
            (byte R, byte G, byte B)? picked;
            try
            {
                picked = await provider.PickAsync(Apply);
            }
            finally
            {
                _previewing = false;
            }
            if (picked is { } c)
            {
                Apply(c);
            }
            else
            {
                SetLinear(before);
            }
        }

        /// <summary>テスト用: スポイト処理を直接起動する(ボタンのクリックと同じ)。</summary>
        internal Task PickFromScreenForTestAsync() => PickFromScreenAsync();
    }
}
