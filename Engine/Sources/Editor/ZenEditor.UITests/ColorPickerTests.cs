using Avalonia.Headless.XUnit;
using System.Linq;
using Avalonia.Media;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.Controls;

namespace ZenEditor.UITests
{
    /// <summary>
    /// ColorView(コントロール)の連動テスト。公開 API は Color(線形 RGBA)/ IsSrgbPreview だけで、R/Hex/Hue 等の
    /// 編集用の派生値は internal(テンプレート結線用)。ここでは InternalsVisibleTo 経由で
    /// 「派生値の編集 → Color と他の派生値が同期する」ことをそのまま検証する(VM なし・DataContext 不使用)。
    /// 導出規則: HSV は線形 RGB から(UE LinearRGBToHSV)、Hex は RRGGBBAA・'#' 無しの 2 欄(sRGB / Linear)。
    /// </summary>
    public sealed class ColorPickerTests
    {
        [AvaloniaFact]
        public void EditLinearR_UpdatesHexAndColor()
        {
            var picker = new ColorView(); // 既定は白(線形 1,1,1,1)
            picker.R = 0f;

            Assert.Equal(0f, picker.Color.R);
            Assert.Equal("00FFFFFF", picker.HexSrgb);   // sRGB(0,1,1) + A
            Assert.Equal("00FFFFFF", picker.HexLinear); // 線形 (0,1,1) + A
        }

        /// <summary>線形 (0.75, 0.25, 0.5) → H=330, S=2/3, V=0.75(sRGB 経由で導出すると別の値になる)。</summary>
        [AvaloniaFact]
        public void Hsv_IsDerivedFromLinear_075_025_05_Gives_330_0667_075()
        {
            var picker = new ColorView { Color = new RgbaF(0.75f, 0.25f, 0.5f, 1f) };

            Assert.Equal(330.0, picker.Hue, 0.5);
            Assert.Equal(2.0 / 3.0, picker.Sat, 0.005);
            Assert.Equal(0.75, picker.Val, 0.005);
        }

        /// <summary>HSV 編集 → 線形 RGB を直接得る(逆変換も線形)。</summary>
        [AvaloniaFact]
        public void EditHsv_WritesLinearRgbDirectly()
        {
            var picker = new ColorView();
            picker.Hue = 330;
            picker.Sat = 2.0 / 3.0;
            picker.Val = 0.75;

            Assert.Equal(0.75f, picker.Color.R, 3);
            Assert.Equal(0.25f, picker.Color.G, 3);
            Assert.Equal(0.5f, picker.Color.B, 3);
        }

        [AvaloniaFact]
        public void SetHexSrgb_UpdatesLinearRgba()
        {
            var picker = new ColorView();
            picker.HexSrgb = "000000FF";

            Assert.Equal(0f, picker.Color.R, 4);
            Assert.Equal(0f, picker.Color.G, 4);
            Assert.Equal(0f, picker.Color.B, 4);
            Assert.Equal(1f, picker.Color.A, 4);

            // sRGB 中間値は線形では暗くなる(符号化を通す)。
            picker.HexSrgb = "808080FF";
            Assert.Equal(ColorMath.SrgbToLinear(128 / 255f), picker.Color.R, 4);
        }

        /// <summary>Hex Linear は線形 float×255 をそのまま(符号化なし)。</summary>
        [AvaloniaFact]
        public void SetHexLinear_UpdatesLinearRgbaWithoutGamma()
        {
            var picker = new ColorView();
            picker.HexLinear = "BF4080FF";

            Assert.Equal(0.749f, picker.Color.R, 3);
            Assert.Equal(0.251f, picker.Color.G, 3);
            Assert.Equal(0.502f, picker.Color.B, 3);
            Assert.Equal(1f, picker.Color.A, 3);
            // 反対側の欄も連動(sRGB 符号化した 8bit)。
            Assert.Equal(ColorMath.ToHex(
                ColorMath.ToByte(ColorMath.LinearToSrgb(0xBF / 255f)),
                ColorMath.ToByte(ColorMath.LinearToSrgb(0x40 / 255f)),
                ColorMath.ToByte(ColorMath.LinearToSrgb(0x80 / 255f)), 255), picker.HexSrgb);
        }

        /// <summary>両 Hex 欄は常に 8 桁・'#' 無し(アルファ 1 でも省略しない)。'#' 付き/6 桁の入力は受け付ける。</summary>
        [AvaloniaFact]
        public void Hex_IsAlways8DigitsWithoutHash_AndParsesLenientInput()
        {
            var picker = new ColorView { Color = new RgbaF(1f, 0f, 0f, 1f) };

            Assert.Equal(8, picker.HexSrgb.Length);
            Assert.Equal(8, picker.HexLinear.Length);
            Assert.DoesNotContain("#", picker.HexSrgb);
            Assert.DoesNotContain("#", picker.HexLinear);
            Assert.Equal("FF0000FF", picker.HexSrgb);

            picker.HexSrgb = "#00FF00"; // 寛容な入力 → 正規化される
            Assert.Equal(0f, picker.Color.R, 4);
            Assert.Equal(1f, picker.Color.G, 4);
            Assert.Equal("00FF00FF", picker.HexSrgb);
        }

        [AvaloniaFact]
        public void EditHsvHue_KeepsHue_NoJumpAtZeroSat()
        {
            var picker = new ColorView();
            picker.Sat = 0.0; // 彩度0
            picker.Hue = 200; // 色相を設定

            // 彩度0でも色相は保持される(飛ばない)。
            Assert.Equal(200, picker.Hue, 1);
        }

        [AvaloniaFact]
        public void SetColor_FromOutside_UpdatesDerived()
        {
            var picker = new ColorView();
            picker.Color = new RgbaF(1f, 0f, 0f, 1f);

            Assert.Equal(1f, picker.R);
            Assert.Equal(0f, picker.G);
            Assert.Equal("FF0000FF", picker.HexSrgb);
            Assert.Equal("FF0000FF", picker.HexLinear);
            Assert.Equal(0, picker.Hue, 1); // 赤 = 色相0
        }

        /// <summary>sRGB Preview OFF: スウォッチは線形値をそのまま 8bit に(ON は符号化)。真値 Color は変わらない。</summary>
        /// <summary>sRGB Preview はスウォッチだけでなく帯(gradient)とホイールにも効く(UE の sRGB Preview と同じ範囲)。</summary>
        [AvaloniaFact]
        public void SrgbPreview_AffectsTrackGradientsAndWheel()
        {
            var picker = new ColorView { Color = new RgbaF(0f, 0.5f, 0f, 1f) };
            var window = new Avalonia.Controls.Window { Content = picker };
            window.Show(); // テンプレート内の帯/ホイールを実体化する
            // S 帯の終端 = HSV(h, 1, v) = 現在色 (0, 0.5, 0) そのもの → G=0.5 の符号化を見る(R/G/B 帯は純色なので現在色を含まない)。
            ColorGradientSlider rBar = picker.GetVisualDescendants().OfType<ColorGradientSlider>().First(b => b.Name == "PART_SBar");
            HsvWheel wheel = picker.GetVisualDescendants().OfType<HsvWheel>().First();

            static byte LastStopG(ColorGradientSlider bar) =>
                ((LinearGradientBrush)bar.TrackBrush!).GradientStops[^1].Color.G;

            Assert.True(wheel.IsSrgbEncoded);
            Assert.Equal(ColorMath.ToByte(ColorMath.LinearToSrgb(0.5f)), LastStopG(rBar)); // 188: G=0.5 を sRGB 符号化

            picker.IsSrgbPreview = false;
            Assert.False(wheel.IsSrgbEncoded);
            Assert.Equal(128, LastStopG(rBar)); // 生の線形バイト
        }

        /// <summary>RGB のみモード: A は 1 に正規化され、Hex は 6 桁、A 行は隠れる。バインドで切替できる。</summary>
        [AvaloniaFact]
        public void AlphaDisabled_NormalisesAlpha_AndUsesSixDigitHex()
        {
            var picker = new ColorView { Color = new RgbaF(1f, 0f, 0f, 0.5f) };
            Assert.Equal("FF000080", picker.HexSrgb);

            picker.IsAlphaEnabled = false;
            Assert.Equal(1f, picker.Color.A);
            Assert.Equal("FF0000", picker.HexSrgb);
            Assert.Equal("FF0000", picker.HexLinear);

            picker.Color = new RgbaF(0f, 1f, 0f, 0.25f); // 外から α 付きで入れても捨てる
            Assert.Equal(1f, picker.Color.A);
            picker.HexSrgb = "0000FF80";                    // 8 桁を貼っても α は無視
            Assert.Equal(1f, picker.Color.A);
            Assert.Equal("0000FF", picker.HexSrgb);

            picker.IsAlphaEnabled = true;
            Assert.Equal("0000FFFF", picker.HexSrgb);
        }

        /// <summary>ボタンのスウォッチは枠(Padding 2)を除いた全面に塗られる(中央寄せで潰れない)。</summary>
        [AvaloniaFact]
        public void ColorPickerButton_SwatchFillsButton()
        {
            var button = new ColorPickerButton { Width = 94, Height = 26, Color = new RgbaF(1f, 0f, 0f, 1f) };
            var window = new Avalonia.Controls.Window { Content = button, Width = 200, Height = 60 };
            window.Show();
            window.UpdateLayout();

            Avalonia.Controls.Border swatch = button.GetVisualDescendants().OfType<Avalonia.Controls.Border>().First(b => b.CornerRadius.TopLeft == 3);
            Assert.InRange(swatch.Bounds.Width, 94 - 4 - 4, 94 - 4);   // Padding 2×2(+ Button 枠線ぶんの誤差)
            Assert.InRange(swatch.Bounds.Height, 26 - 4 - 4, 26 - 4);
            window.Close();
        }

        [AvaloniaFact]
        public void SrgbPreview_Off_ShowsRawLinearBytes()
        {
            var picker = new ColorView { Color = new RgbaF(0.5f, 0.5f, 0.5f, 1f) };
            Assert.True(picker.IsSrgbPreview);
            Assert.Equal(ColorMath.ToByte(ColorMath.LinearToSrgb(0.5f)), picker.SwatchColor.R); // 188

            picker.IsSrgbPreview = false;
            Assert.Equal(128, picker.SwatchColor.R); // 0.5×255
            Assert.Equal(new RgbaF(0.5f, 0.5f, 0.5f, 1f), picker.Color);

            picker.OldColor = new RgbaF(0.5f, 0f, 0f, 1f);
            Assert.Equal(128, picker.OldSwatchColor.R);
            picker.IsSrgbPreview = true;
            Assert.Equal(188, picker.OldSwatchColor.R);
        }

        /// <summary>既定テーマはコントロール自身がロードする(ホストのリソース登録なしで描画できる)。</summary>
        [AvaloniaFact]
        public void DefaultTheme_AppliesWithoutHostResources()
        {
            var picker = new ColorView { Color = new RgbaF(0f, 1f, 0f, 1f) };
            var window = new Avalonia.Controls.Window { Content = picker };
            window.Show();

            // テンプレートが当たり、帯スライダ(PART_*)が生成されている。
            Assert.NotNull(picker.GetVisualDescendantOfType<HsvWheel>());
            Assert.NotNull(picker.GetVisualDescendantOfType<ColorGradientSlider>());
            window.Close();
        }

        /// <summary>ドロップダウン編集子: Color の外部代入がスウォッチとピッカーへ伝わる(窓を開かなくても動く)。</summary>
        [AvaloniaFact]
        public void ColorPickerButton_ColorRoundTrip()
        {
            var button = new ColorPickerButton();
            Assert.False(button.IsEditing);
            Assert.True(button.IsSrgbPreview);

            button.Color = new RgbaF(0f, 0f, 1f, 1f);
            Assert.Equal(new RgbaF(0f, 0f, 1f, 1f), button.Color);
        }
    }

    internal static class VisualTreeTestExtensions
    {
        public static T? GetVisualDescendantOfType<T>(this Avalonia.Visual root) where T : class
        {
            foreach (Avalonia.Visual child in Avalonia.VisualTree.VisualExtensions.GetVisualChildren(root))
            {
                if (child is T hit)
                {
                    return hit;
                }
                if (child.GetVisualDescendantOfType<T>() is { } deeper)
                {
                    return deeper;
                }
            }
            return null;
        }
    }

    /// <summary>スポイト(スクリーンカラーピック)のプレビュー/確定/キャンセル。</summary>
    public static class ColorPickerEyedropperTests
    {
        /// <summary>スポイト: ピック中はピッカー内(スウォッチ/R/G/B)だけがリアルタイムに追従し、Color(外部)は動かない。Esc(null)なら開始前へ戻り、クリック(値)で Color を確定する。</summary>
        public sealed class FakeScreenColorProvider : IScreenColorProvider
        {
            public (byte R, byte G, byte B)[] Previews { get; init; } = System.Array.Empty<(byte, byte, byte)>();
            public (byte R, byte G, byte B)? Result { get; init; }
            public System.Action? OnPreviewApplied { get; init; }

            public System.Threading.Tasks.Task<(byte R, byte G, byte B)?> PickAsync(System.Action<(byte R, byte G, byte B)>? onPreview = null)
            {
                foreach ((byte R, byte G, byte B) preview in Previews)
                {
                    onPreview?.Invoke(preview);
                    OnPreviewApplied?.Invoke();
                }
                return System.Threading.Tasks.Task.FromResult(Result);
            }
        }

        [AvaloniaFact]
        public static async System.Threading.Tasks.Task Eyedropper_PreviewsLiveAndEscapeRestores()
        {
            var start = new RgbaF(0.1f, 0.2f, 0.3f, 0.5f);
            float previewR = -1f;
            RgbaF colorDuringPreview = default;
            int colorChanges = 0;
            var picker = new ColorView { Color = start };
            picker.PropertyChanged += (_, e) => { if (e.Property == ColorView.ColorProperty) { colorChanges++; } };
            picker.ScreenColorProvider = new FakeScreenColorProvider
            {
                Previews = new[] { ((byte)255, (byte)0, (byte)0) },
                Result = null,
                OnPreviewApplied = () => { previewR = picker.R; colorDuringPreview = picker.Color; },
            };
            await picker.PickFromScreenForTestAsync();
            Assert.Equal(1f, previewR, 3);								// ピッカー内(R)は赤に追従
            Assert.Equal(start.R, colorDuringPreview.R, 5);				// 外部 Color はプレビュー中も不変
            Assert.Equal(0, colorChanges);								// Esc まで一度も Color は変わらない
            Assert.Equal(start.R, picker.Color.R, 5);					// Esc → 開始前のまま
            Assert.Equal(start.R, picker.R, 5);							// 表示も戻る
            Assert.Equal(0.5f, picker.A, 3);
        }

        [AvaloniaFact]
        public static async System.Threading.Tasks.Task Eyedropper_ClickCommitsPickedColor()
        {
            var picker = new ColorView { Color = new RgbaF(0.1f, 0.2f, 0.3f, 1f) };
            picker.ScreenColorProvider = new FakeScreenColorProvider
            {
                Previews = new[] { ((byte)0, (byte)0, (byte)255) },
                Result = ((byte)0, (byte)255, (byte)0),
            };
            await picker.PickFromScreenForTestAsync();
            Assert.Equal(0f, picker.Color.R, 5);
            Assert.Equal(1f, picker.Color.G, 5);
            Assert.Equal(0f, picker.Color.B, 5);
        }
    }
}
