using System.ComponentModel;
using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;
using ZenEditor.Controls;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;
using ZenEditor.Controls.Tracks;
using ZenEditor.UI;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// UI テーマ確認用のウィジェットギャラリータブ。データバインドは行わず、
    /// ゲームエンジンエディタで使う各種コントロールを並べて見た目を点検するためだけの画面。
    /// 二重オープンはタブの重複判定キーで防ぐ(既存があれば前面化)。
    /// </summary>
    public partial class ThemeGalleryView : UserControl
    {
        private const string TabDedupeKey = "ThemeGallery";

        public ThemeGalleryView()
        {
            InitializeComponent();
            SetupCurveCard();
            SetupTrackCard();
            SetupGradientCard();
        }

        /// <summary>Color Gradient カード: 火の色ランプ(黒→赤→橙→白・不透明度はフェード)と、不透明度なしのステップ 4 色。</summary>
        private void SetupGradientCard()
        {
            if (this.FindControl<ColorGradientEditor>("GalleryGradient") is { } fire)
            {
                var g = new ColorGradient(new RgbaF(0f, 0f, 0f, 0f), new RgbaF(1f, 1f, 1f, 1f));
                g.AddColorStop(0.35f, new RgbaF(1f, 0.05f, 0f, 1f));
                g.AddColorStop(0.7f, new RgbaF(1f, 0.5f, 0.05f, 1f));
                g.AddAlphaStop(0.2f, 1f);
                g.AddAlphaStop(0.85f, 1f);
                fire.Gradient = g;
            }
            if (this.FindControl<ColorGradientEditor>("GalleryGradientRgb") is { } steps)
            {
                var g = new ColorGradient(new RgbaF(0.1f, 0.3f, 1f, 1f), new RgbaF(1f, 0.9f, 0.2f, 1f))
                {
                    Interpolation = GradientInterpolation.Constant,
                };
                g.AddColorStop(0.25f, new RgbaF(0.1f, 0.8f, 0.3f, 1f));
                g.AddColorStop(0.5f, new RgbaF(0.9f, 0.2f, 0.6f, 1f));
                steps.Gradient = g;
            }
        }

        /// <summary>
        /// Timeline / Curve Editor カード: 30fps・0..120 tick のシーケンス相当。X/Y/Z の 3 カーブ(Auto/ステップ/手置き傾き)を
        /// 入れて、ルーラとカーブビューで時間軸(TimeViewport)と再生ヘッドを共有する。
        /// </summary>
        private void SetupCurveCard()
        {
            var ruler = this.FindControl<TimeRuler>("GalleryRuler");
            var curves = this.FindControl<CurveEditorView>("GalleryCurves");
            if (ruler == null || curves == null)
            {
                return;
            }
            var time = new TimeViewport { Rate = TimeRate.Fps30, DisplayMode = TimeDisplayMode.Frames };
            time.SetContentRange(0, 120);
            time.SetRange(-5, 125);
            var state = new CurveEditorState(time);
            state.Values.SetRange(-1.5, 3.5);

            var x = new FloatCurve(TimeRate.Fps30);
            x.AddKey(0, 0);
            x.AddKey(30, 2);
            x.AddKey(60, 2);
            x.AddKey(120, 0);
            var y = new FloatCurve(TimeRate.Fps30);
            y.AddKey(0, 1, CurveInterpolation.Constant);
            y.AddKey(40, 3, CurveInterpolation.Constant);
            y.AddKey(80, 0.5f, CurveInterpolation.Constant);
            y.AddKey(120, 1, CurveInterpolation.Constant);
            var z = new FloatCurve(TimeRate.Fps30);
            uint z0 = z.AddKey(0, -1, tangentMode: TangentMode.User);
            uint z1 = z.AddKey(60, 1, tangentMode: TangentMode.Broken);
            z.AddKey(120, -1, tangentMode: TangentMode.User);
            z.TryGetKey(z0, out CurveKey kz0);
            z.SetKey(kz0.WithSlopes(4, 4));
            z.TryGetKey(z1, out CurveKey kz1);
            z.SetKey(kz1.WithSlopes(0, -3));

            state.AddTrack(x, "X", 0);
            state.AddTrack(y, "Y", 1);
            state.AddTrack(z, "Z", 2);
            state.Select(new KeyRef(2, z1)); // ハンドルの見た目を最初から出す

            ruler.Viewport = time;
            ruler.Playhead = 45;
            curves.State = state;
            var inspector = this.FindControl<CurveKeyInspector>("GalleryKeyInspector");
            if (inspector != null) { inspector.State = state; }
            curves.Playhead = 45;
            ruler.PlayheadChanged += (_, e) => curves.Playhead = e.NewTick;
        }

        /// <summary>
        /// Sequencer / Track Area カード: 30fps・0..150 tick。カメラカット(区間・重なり禁止)、キャラクター(親行 = まとめキー)配下に
        /// Transform(カーブ束のドープシート)・Visibility(区間)・Events(キー列)。見出し列・ルーラ・トラック領域・再生バーが
        /// 時間軸と再生ヘッドを共有する。
        /// </summary>
        private void SetupTrackCard()
        {
            var ruler = this.FindControl<TimeRuler>("GalleryTrackRuler");
            var header = this.FindControl<TrackHeaderView>("GalleryTrackHeader");
            var area = this.FindControl<TrackAreaView>("GalleryTracks");
            var transport = this.FindControl<TransportBar>("GalleryTransport");
            if (ruler == null || header == null || area == null || transport == null)
            {
                return;
            }
            var time = new TimeViewport { Rate = TimeRate.Fps30, DisplayMode = TimeDisplayMode.Frames };
            time.SetContentRange(0, 150);
            time.SetRange(-5, 155);
            var state = new TrackAreaState(time);

            var cuts = new SectionChannel(allowOverlap: false);
            cuts.AddSection(0, 60, "Cam_A");
            cuts.AddSection(60, 110, "Cam_B");
            cuts.AddSection(110, 150, "Cam_A");
            state.Rows.Add(new TrackRow("Camera Cuts", sections: cuts, colorIndex: 4));

            var transform = new CurveSet(CurveSetKind.Vector3, TimeRate.Fps30);
            transform.AddKeys(0, new float[] { 0, 0, 0 });
            transform.AddKeys(45, new float[] { 1, 2, 0 });
            transform.AddKeys(90, new float[] { 3, 2, 1 });
            transform.AddKeys(150, new float[] { 3, 0, 0 });
            var visibility = new SectionChannel();
            visibility.AddSection(0, 120, "Visible");
            var events = new EventKeyChannel();
            events.AddKey(30, "Footstep");
            events.AddKey(75, "Footstep");
            events.AddKey(120, "Wave");

            var hero = new TrackRow("Hero") { Tag = "binding:hero" };
            hero.Children.Add(new TrackRow("Transform", keys: new CurveKeyChannel(transform), colorIndex: 0));
            hero.Children.Add(new TrackRow("Visibility", sections: visibility, colorIndex: 1));
            hero.Children.Add(new TrackRow("Events", keys: events, colorIndex: 2));
            state.Rows.Add(hero);

            var propKeys = new EventKeyChannel();
            propKeys.AddKey(10);
            propKeys.AddKey(50);
            propKeys.AddKey(100);
            var lamp = new TrackRow("Lamp");
            lamp.Children.Add(new TrackRow("Light.Intensity", keys: propKeys, colorIndex: 3));
            state.Rows.Add(lamp);
            state.Select(new TrackItemRef(hero, TrackItemKind.SummaryKey, 45));

            ruler.Viewport = time;
            header.State = state;
            area.State = state;
            transport.RangeStart = 0;
            transport.RangeEnd = 150;
            ruler.Playhead = 45;
            area.Playhead = 45;
            transport.Playhead = 45;
            ruler.PlayheadChanged += (_, e) => { area.Playhead = e.NewTick; transport.Playhead = e.NewTick; };
            transport.PlayheadChanged += (_, e) => { area.Playhead = e.NewTick; ruler.Playhead = e.NewTick; };
        }

        /// <summary>ギャラリータブを開く(既に開いていれば前面化)。</summary>
        public static void ShowSingleton()
        {
            // メニュー項目クリック直後はメニューが閉じて元の窓が再アクティブ化されるため、
            // 次サイクルで開かないと背面に回ってしまう。
            Dispatcher.UIThread.Post(() =>
            {
                if (EditorTabWindow.TryActivateExisting(TabDedupeKey))
                {
                    return;
                }
                EditorTabWindow.Open(new ThemeGalleryView(), new TabDocument(), TabDedupeKey);
            }, DispatcherPriority.Background);
        }

        /// <summary>タブ契約(タイトルのみ。状態を持たない静的ギャラリー)。</summary>
        private sealed class TabDocument : IEditorTabDocument
        {
            public event PropertyChangedEventHandler? PropertyChanged
            {
                add { }
                remove { }
            }

            public string TabTitle => "Theme Gallery";
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
