using System;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Headless.XUnit;
using Avalonia.Markup.Xaml.Styling;
using Avalonia.Media;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Xunit;

namespace ZenEditor.UITests
{
    /// <summary>
    /// Slider の見た目はテーマ(ZenDarkTheme)が持つ —— 使う側が Width/Height や色を個別指定しない。
    ///
    /// <para>
    /// ここで確かめたいのは「テーマが**効いている**こと」。Fluent の Slider は ControlTheme 内で
    /// <c>SliderHorizontalHeight</c> のようなリソースキーを引くので、上書き側のキー名を 1 文字間違えても
    /// **エラーにならず、ただ既定のまま**になる(= 見た目が変わらないことに気づけない)。寸法を実測して押さえる。
    /// </para>
    /// </summary>
    public class SliderThemeTests
    {
        private static Window ShowWindow(bool withZenTheme)
        {
            var slider = new Slider
            {
                Minimum = 0,
                Maximum = 8,
                Value = 4,
                Width = 120,
                VerticalAlignment = Avalonia.Layout.VerticalAlignment.Center,
            };
            var window = new Window { Width = 400, Height = 200, Content = slider };
            if (withZenTheme)
            {
                window.Styles.Add(new StyleInclude(new Uri("avares://ZenEditor.UITests/"))
                {
                    Source = new Uri("avares://ZenEditor.App/Themes/ZenDarkTheme.axaml"),
                });
            }
            window.Show();
            Dispatcher.UIThread.RunJobs();
            window.UpdateLayout();
            return window;
        }

        private static Slider SliderOf(Window window) => window.GetVisualDescendants().OfType<Slider>().Single();

        [AvaloniaFact]
        public void ZenTheme_MakesTheSliderThin_UnlikeTheFluentDefault()
        {
            double fluent = SliderOf(ShowWindow(withZenTheme: false)).Bounds.Height;
            double zen = SliderOf(ShowWindow(withZenTheme: true)).Bounds.Height;

            // Fluent 既定はタッチ前提で背が高い(版によって値は変わるので、具体値ではなく「明確に低い」で押さえる)。
            Assert.True(zen < fluent - 8, $"テーマが効いていない(Zen {zen} / Fluent 既定 {fluent})");
            Assert.InRange(zen, 12, 24); // ツールバー 1 行に収まる高さ
        }

        [AvaloniaFact]
        public void Thumb_IsSmallAndCapsuleShaped_NotTheLargeFluentCircle()
        {
            Window window = ShowWindow(withZenTheme: true);
            Thumb thumb = window.GetVisualDescendants().OfType<Thumb>().Single();

            // 縦長(掴む場所が分かる)・小さい。丸い大つまみ(Fluent 既定 20x20)ではない。
            Assert.InRange(thumb.Bounds.Width, 6, 12);
            Assert.InRange(thumb.Bounds.Height, 12, 18);
            Assert.True(thumb.Bounds.Height > thumb.Bounds.Width, "つまみは縦長(カプセル)にする");
        }

        [AvaloniaFact]
        public void ValueSideUsesTheAccent_AndTheGrooveStandsOutFromTheBackground()
        {
            Window window = ShowWindow(withZenTheme: true);

            // 値側 / 未到達側はテンプレート内の 2 つの RepeatButton(Decrease = 値側)。
            RepeatButton[] parts = window.GetVisualDescendants().OfType<RepeatButton>().ToArray();
            Assert.Equal(2, parts.Length);
            Color accent = BackgroundOf(parts, "PART_DecreaseButton");
            Color track = BackgroundOf(parts, "PART_IncreaseButton");

            Assert.Equal(Color.Parse("#3D7EAF"), accent); // ZenAccentColor(既定の本文色のままなら未適用)
            Assert.True(Luminance(track) < Luminance(accent), "溝は値側より暗い(どこまで進んだか分かる)");

            // 溝は**地より明るい**。地(#1E2225)に近い暗色だと、細い帯では見えず「スライダーが無い」ように見える。
            double panel = Luminance(Color.Parse("#1E2225"));
            Assert.True(Luminance(track) > panel, $"溝が地に沈んでいる(溝 {Luminance(track):0.###} / 地 {panel:0.###})");
            Assert.True(Luminance(track) - panel > 0.08, "溝と地の明度差が足りない(細い帯では見えない)");
        }

        [AvaloniaFact]
        public void TrackIsThin_SoItReadsAsAGroove()
        {
            Window window = ShowWindow(withZenTheme: true);
            // 実際に描かれる帯は RepeatButton の中の Border(RepeatButton 自体は当たり判定ぶん高い)。
            Border[] bands = window.GetVisualDescendants().OfType<Border>()
                .Where(b => b.Name == "TrackBackground").ToArray();

            Assert.Equal(2, bands.Length);
            Assert.All(bands, b => Assert.InRange(b.Bounds.Height, 2, 5)); // 太い帯ではなく細い溝
        }

        [AvaloniaFact]
        public void TrackAndThumbStayInsideTheSlider_SoTheGrooveIsActuallyDrawn()
        {
            // **色が正しくても見えない**ことがある: 背を低くすると、Fluent のテンプレートは余白行のぶんトラックを
            // 下へ押し出し、帯がコントロールの外へ出てクリップされる(つまみだけ見えて溝が消える)。
            // 色ではなく**位置**を確かめる。
            Window window = ShowWindow(withZenTheme: true);
            Slider slider = SliderOf(window);
            double height = slider.Bounds.Height;

            foreach (Border band in window.GetVisualDescendants().OfType<Border>().Where(b => b.Name == "TrackBackground"))
            {
                Point? top = band.TranslatePoint(new Point(0, 0), slider);
                Assert.NotNull(top);
                double y = top!.Value.Y;
                Assert.True(y >= 0 && y + band.Bounds.Height <= height,
                    $"トラック帯がスライダーの外(y {y}..{y + band.Bounds.Height} / 高さ {height})= 描かれない");
            }

            Thumb thumb = window.GetVisualDescendants().OfType<Thumb>().Single();
            Point thumbTop = thumb.TranslatePoint(new Point(0, 0), slider)!.Value;
            Assert.True(thumbTop.Y >= 0 && thumbTop.Y + thumb.Bounds.Height <= height, "つまみがスライダーの外");
        }

        private static Color BackgroundOf(RepeatButton[] parts, string name) =>
            Assert.IsType<SolidColorBrush>(parts.Single(p => p.Name == name).Background).Color;

        private static double Luminance(Color c) => (0.2126 * c.R + 0.7152 * c.G + 0.0722 * c.B) / 255.0;
    }
}
