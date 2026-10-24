using System;
using System.Collections.Generic;
using System.Collections.Specialized;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Media;
using ZenEditor.Controls;
using ZenEditor.UI;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// アニメプレビュー(Skeleton/AnimClip)のタブコンテンツ(アセットごとに 1 タブ)。
    /// 左 = ランタイム第 2 窓の SetParent 埋め込み(ボーンは DebugDraw)、右 = joint 階層+TRS。
    /// read-only product なので Save/dirty は持たない(Mesh ビューアの詳細パネルは見せない)。
    /// </summary>
    public partial class AnimationPreviewEditorView : UserControl
    {
        public AnimationPreviewEditorView()
        {
            InitializeComponent();
            var timeline = this.FindControl<AnimTimelineControl>("Timeline")!;
            DataContextChanged += (_, _) =>
            {
                if (DataContext is ViewModels.AnimationPreviewViewModel vm)
                {
                    vm.AttachHost(this.FindControl<ExternalHwndHost>("Host")!);
                    timeline.BindMarkers(vm.Markers);
                }
            };
            // スクラブはコントロール側イベント(フレームスナップ済み時刻)→ Seek(seekSeq 前進)。
            // CurrentTime の表示反映は OneWay バインドなのでループしない。
            timeline.Scrubbed += time =>
            {
                if (DataContext is ViewModels.AnimationPreviewViewModel vm)
                {
                    vm.Seek(time);
                }
            };
        }
    }

    /// <summary>
    /// ツリー行のインデントガイド線(DCC 流の │ ├ └)を描く軽量コントロール。1 列 = 14px。
    /// 列 k(k &lt; Depth-1)= 祖先のパススルー縦線(GuideContinues[k] のとき)。
    /// 列 Depth-1 = この行の接続(上半分の縦線+右へ水平。後続兄弟がいれば下半分も)。
    /// ルート(Depth=0)は幅 0。行ごとの描画なので隣接行と縦線が繋がって連続線に見える。
    /// </summary>
    public sealed class TreeGuideControl : Control
    {
        public static readonly StyledProperty<ViewModels.AnimJointNodeViewModel?> NodeProperty =
            AvaloniaProperty.Register<TreeGuideControl, ViewModels.AnimJointNodeViewModel?>(nameof(Node));

        private const double Indent = 14.0;
        private static readonly IBrush LineBrush = new SolidColorBrush(Color.Parse("#3E444A"));

        static TreeGuideControl()
        {
            AffectsMeasure<TreeGuideControl>(NodeProperty);
            AffectsRender<TreeGuideControl>(NodeProperty);
        }

        public ViewModels.AnimJointNodeViewModel? Node
        {
            get => GetValue(NodeProperty);
            set => SetValue(NodeProperty, value);
        }

        protected override Size MeasureOverride(Size availableSize) =>
            new((Node?.Depth ?? 0) * Indent, 0.0);

        public override void Render(DrawingContext context)
        {
            ViewModels.AnimJointNodeViewModel? node = Node;
            if (node == null || node.Depth == 0)
            {
                return;
            }
            var pen = new Pen(LineBrush, 1.0);
            double height = Bounds.Height;
            double mid = Math.Floor(height * 0.5) + 0.5; // 1px 線のスナップ(にじみ防止)
            bool[] guides = node.GuideContinues;
            for (int k = 0; k < node.Depth; ++k)
            {
                double x = k * Indent + 6.5;
                bool ownColumn = k == node.Depth - 1;
                bool continues = k < guides.Length && guides[k];
                if (ownColumn)
                {
                    // ├ / └: 上半分は常に、下半分は後続兄弟がいるときだけ。右へ水平でシェブロンに接続。
                    context.DrawLine(pen, new Point(x, 0), new Point(x, continues ? height : mid));
                    context.DrawLine(pen, new Point(x, mid), new Point(node.Depth * Indent, mid));
                }
                else if (continues)
                {
                    context.DrawLine(pen, new Point(x, 0), new Point(x, height));
                }
            }
        }
    }

    /// <summary>
    /// アニメーションのフレームタイムライン。1 コントロールで定規(フレーム目盛+番号ラベル)・
    /// 再生ヘッド(縦線+現在フレームのバッジ)・ClipMarker tick を描き、クリック/ドラッグの
    /// スクラブ(フレームスナップ)を <see cref="Scrubbed"/> で通知する。
    /// 表示は CurrentTime/Duration/FrameRate バインドから毎回計算(内部状態はドラッグ捕捉のみ)。
    /// </summary>
    public sealed class AnimTimelineControl : Control
    {
        public static readonly StyledProperty<double> DurationProperty =
            AvaloniaProperty.Register<AnimTimelineControl, double>(nameof(Duration));
        public static readonly StyledProperty<double> FrameRateProperty =
            AvaloniaProperty.Register<AnimTimelineControl, double>(nameof(FrameRate));
        public static readonly StyledProperty<double> CurrentTimeProperty =
            AvaloniaProperty.Register<AnimTimelineControl, double>(nameof(CurrentTime));

        // 配色(ビューア共通のダークパレットに合わせる)。
        private static readonly IBrush TrackBrush = new SolidColorBrush(Color.Parse("#14171A"));
        private static readonly IBrush PlayedBrush = new SolidColorBrush(Color.Parse("#232A31"));
        private static readonly Pen MinorTickPen = new(new SolidColorBrush(Color.Parse("#333A41")), 1.0);
        private static readonly Pen MajorTickPen = new(new SolidColorBrush(Color.Parse("#59626B")), 1.0);
        private static readonly IBrush LabelBrush = new SolidColorBrush(Color.Parse("#8A9096"));
        private static readonly Pen MarkerPen = new(new SolidColorBrush(Color.Parse("#E8A33D")), 2.0);
        private static readonly IBrush PlayheadBrush = new SolidColorBrush(Color.Parse("#4FC1FF"));
        private static readonly Pen PlayheadPen = new(new SolidColorBrush(Color.Parse("#4FC1FF")), 1.5);
        private static readonly IBrush BadgeTextBrush = new SolidColorBrush(Color.Parse("#10314A"));
        private static readonly Typeface LabelTypeface = new("Consolas");

        // 番号ラベルの間隔候補(1,2,5×10^k 系列)。
        private static readonly int[] MajorStepCandidates = { 1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000 };

        private IReadOnlyList<ViewModels.AnimMarkerViewModel>? _markers;
        private bool _dragging;
        // 定規ラベル(FormattedText = 字形整形が主コスト)は (lastFrame, majorStep) が変わるまで使い回す。
        // 再生中は CurrentTime だけが毎メッセージ変わり Render が走るので、ラベルの再整形を避ける。
        private readonly List<FormattedText> _labelCache = new();
        private (int LastFrame, int MajorStep) _labelCacheKey = (-1, -1);

        /// <summary>スクラブ確定時刻(秒・フレームスナップ済み)。押下/ドラッグのたびに発火。</summary>
        public event Action<float>? Scrubbed;

        static AnimTimelineControl()
        {
            AffectsRender<AnimTimelineControl>(DurationProperty, FrameRateProperty, CurrentTimeProperty);
        }

        public double Duration
        {
            get => GetValue(DurationProperty);
            set => SetValue(DurationProperty, value);
        }

        public double FrameRate
        {
            get => GetValue(FrameRateProperty);
            set => SetValue(FrameRateProperty, value);
        }

        public double CurrentTime
        {
            get => GetValue(CurrentTimeProperty);
            set => SetValue(CurrentTimeProperty, value);
        }

        public void BindMarkers(System.Collections.ObjectModel.ObservableCollection<ViewModels.AnimMarkerViewModel> markers)
        {
            _markers = markers;
            markers.CollectionChanged += (_, _) => InvalidateVisual();
            InvalidateVisual();
        }

        //--- スクラブ(押下位置へ即ジャンプ+ドラッグ追従。時刻はフレームへスナップ)---

        protected override void OnPointerPressed(PointerPressedEventArgs e)
        {
            base.OnPointerPressed(e);
            _dragging = true;
            e.Pointer.Capture(this);
            ScrubTo(e.GetPosition(this).X);
            e.Handled = true;
        }

        protected override void OnPointerMoved(PointerEventArgs e)
        {
            base.OnPointerMoved(e);
            if (_dragging)
            {
                ScrubTo(e.GetPosition(this).X);
                e.Handled = true;
            }
        }

        protected override void OnPointerReleased(PointerReleasedEventArgs e)
        {
            base.OnPointerReleased(e);
            _dragging = false;
            e.Pointer.Capture(null);
        }

        // 押下中にキャプチャを失った(ウィンドウ非アクティブ化/ポップアップ等)場合は Released が来ない。
        // ドラッグ状態を残すと以後のホバー移動が Seek し続けるので、ここで確実に落とす。
        protected override void OnPointerCaptureLost(PointerCaptureLostEventArgs e)
        {
            base.OnPointerCaptureLost(e);
            _dragging = false;
        }

        private void ScrubTo(double x)
        {
            double duration = Duration;
            double rate = FrameRate;
            double width = Bounds.Width;
            if (duration <= 0.0 || width <= 0.0)
            {
                return;
            }
            double time = Math.Clamp(x / width, 0.0, 1.0) * duration;
            if (rate > 0.0)
            {
                time = Math.Clamp(Math.Round(time * rate) / rate, 0.0, duration);
            }
            Scrubbed?.Invoke((float)time);
        }

        //--- 描画 ---

        public override void Render(DrawingContext context)
        {
            double width = Bounds.Width;
            double height = Bounds.Height;
            if (width <= 0 || height <= 0)
            {
                return;
            }
            context.FillRectangle(TrackBrush, new Rect(0, 0, width, height), 3.0f);

            double duration = Duration;
            double rate = FrameRate;
            if (duration <= 0.0)
            {
                return;
            }
            int lastFrame = rate > 0.0 ? Math.Max(1, (int)Math.Round(duration * rate)) : 0;
            double playheadX = Math.Clamp(CurrentTime / duration, 0.0, 1.0) * width;

            // 経過領域(再生ヘッドまで)をわずかに明るく塗る=進行が一目で分かる。
            context.FillRectangle(PlayedBrush, new Rect(0, 0, playheadX, height), 3.0f);

            if (lastFrame > 0)
            {
                double pxPerFrame = width / lastFrame;
                // 番号ラベルの間隔: 1,2,5×10^k 系列から「ラベル同士が 48px 以上離れる」最小の段を選ぶ
                //(拡大率に応じて密度が変わる定規)。
                int majorStep = 1;
                foreach (int step in MajorStepCandidates)
                {
                    majorStep = step;
                    if (step * pxPerFrame >= 48.0)
                    {
                        break;
                    }
                }
                // 毎フレームの小目盛(拡大時のみ=詰まったら省く)。
                if (pxPerFrame >= 5.0)
                {
                    for (int frame = 0; frame <= lastFrame; ++frame)
                    {
                        double x = Math.Floor(frame * pxPerFrame) + 0.5;
                        context.DrawLine(MinorTickPen, new Point(x, height - 5), new Point(x, height));
                    }
                }
                if (_labelCacheKey != (lastFrame, majorStep))
                {
                    _labelCache.Clear();
                    for (int frame = 0; frame <= lastFrame; frame += majorStep)
                    {
                        _labelCache.Add(new FormattedText(frame.ToString(),
                            System.Globalization.CultureInfo.InvariantCulture, FlowDirection.LeftToRight,
                            LabelTypeface, 10.0, LabelBrush));
                    }
                    _labelCacheKey = (lastFrame, majorStep);
                }
                for (int i = 0; i < _labelCache.Count; ++i)
                {
                    double x = Math.Floor(i * majorStep * pxPerFrame) + 0.5;
                    context.DrawLine(MajorTickPen, new Point(x, height - 11), new Point(x, height));
                    FormattedText label = _labelCache[i];
                    // 端のラベルがはみ出さないよう内側へ寄せる。
                    double labelX = Math.Min(x + 3.0, width - label.Width - 2.0);
                    context.DrawText(label, new Point(Math.Max(2.0, labelX), 1.0));
                }
            }

            // ClipMarker(イベント)tick。
            if (_markers != null)
            {
                foreach (ViewModels.AnimMarkerViewModel marker in _markers)
                {
                    double x = Math.Clamp(marker.Fraction, 0.0, 1.0) * width;
                    context.DrawLine(MarkerPen, new Point(x, height - 8), new Point(x, height));
                }
            }

            // 再生ヘッド: 縦線+現在フレームのバッジ(定規の上に重ねる。端では内側へクランプ)。
            context.DrawLine(PlayheadPen, new Point(playheadX, 0), new Point(playheadX, height));
            if (rate > 0.0)
            {
                int currentFrame = (int)Math.Round(Math.Clamp(CurrentTime, 0.0, duration) * rate);
                var badgeText = new FormattedText(currentFrame.ToString(),
                    System.Globalization.CultureInfo.InvariantCulture, FlowDirection.LeftToRight,
                    LabelTypeface, 10.0, BadgeTextBrush);
                double badgeWidth = badgeText.Width + 8.0;
                const double badgeHeight = 14.0;
                double badgeX = Math.Clamp(playheadX - badgeWidth * 0.5, 0.0, Math.Max(0.0, width - badgeWidth));
                var badgeRect = new Rect(badgeX, 0.0, badgeWidth, badgeHeight);
                context.FillRectangle(PlayheadBrush, badgeRect, 3.0f);
                context.DrawText(badgeText, new Point(badgeX + 4.0, 1.0));
            }
        }
    }

    /// <summary>
    /// アニメプレビュータブを <see cref="ZenEditor.RuntimePreview.IPreviewWindowShell"/> として
    /// AssetPreviewService へ渡す薄い殻(MeshPreviewWindowShell と同形)。
    /// </summary>
    public sealed class AnimationPreviewWindowShell : ZenEditor.RuntimePreview.IPreviewWindowShell
    {
        private readonly EditorTab _tab;
        private readonly ViewModels.AnimationPreviewViewModel _vm;

        public AnimationPreviewWindowShell(ulong sessionId, EditorTab tab,
            ViewModels.AnimationPreviewViewModel vm)
        {
            SessionId = sessionId;
            _tab = tab;
            _vm = vm;
            _tab.Closed += () => Closed?.Invoke();
        }

        public ulong SessionId { get; }

        public ExternalHwndHost? Host => _vm.Host;

        public event Action? Closed;
        public void Activate() => _tab.Activate();
        public void Close() => _tab.Close();
    }
}
