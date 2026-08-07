using System;
using System.Collections.Generic;
using System.Collections.Specialized;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;
using ZenEditor.Controls;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// アニメプレビュー(Skeleton/AnimClip)のタブコンテンツ(アセットごとに 1 タブ)。
    /// 左 = ランタイム第 2 窓の SetParent 埋め込み(ボーンは DebugDraw)、右 = joint 階層+TRS。
    /// read-only product なので Save/dirty は持たない(Mesh ビューアの詳細パネルは見せない)。
    /// </summary>
    public partial class AnimationPreviewEditorView : UserControl
    {
        private bool _scrubbing;

        public AnimationPreviewEditorView()
        {
            InitializeComponent();
            DataContextChanged += (_, _) =>
            {
                if (DataContext is ViewModels.AnimationPreviewViewModel vm)
                {
                    vm.AttachHost(this.FindControl<ExternalHwndHost>("Host")!);
                    var ticks = this.FindControl<AnimTimelineTicks>("MarkerTicks")!;
                    ticks.BindMarkers(vm.Markers);
                }
            };

            // スクラブ: 掴んでいる間だけ Slider.Value の変化を Seek として送る(再生中の
            // ランタイム時刻反映(OneWay バインド)によるループを構造的に避ける)。
            var slider = this.FindControl<Slider>("TimeSlider")!;
            slider.AddHandler(PointerPressedEvent, (_, _) => _scrubbing = true,
                RoutingStrategies.Tunnel);
            slider.AddHandler(PointerReleasedEvent, (_, _) => _scrubbing = false,
                RoutingStrategies.Tunnel);
            slider.PropertyChanged += (_, e) =>
            {
                if (_scrubbing && e.Property == RangeBase.ValueProperty
                    && DataContext is ViewModels.AnimationPreviewViewModel vm)
                {
                    vm.Seek((float)slider.Value);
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
    /// タイムラインの ClipMarker tick(縦線)を描く軽量コントロール。位置 = Fraction × 幅。
    /// ItemsControl+Canvas の実測幅バインドより単純で、マーカー数が多くても 1 描画で済む。
    /// </summary>
    public sealed class AnimTimelineTicks : Control
    {
        private static readonly IBrush TickBrush = new SolidColorBrush(Color.Parse("#E8A33D"));

        private IReadOnlyList<ViewModels.AnimMarkerViewModel>? _markers;

        public void BindMarkers(System.Collections.ObjectModel.ObservableCollection<ViewModels.AnimMarkerViewModel> markers)
        {
            _markers = markers;
            markers.CollectionChanged += (_, _) => InvalidateVisual();
            InvalidateVisual();
        }

        public override void Render(DrawingContext context)
        {
            if (_markers == null || _markers.Count == 0 || Bounds.Width <= 0)
            {
                return;
            }
            var pen = new Pen(TickBrush, 2.0);
            foreach (ViewModels.AnimMarkerViewModel marker in _markers)
            {
                double x = Math.Clamp(marker.Fraction, 0.0, 1.0) * Bounds.Width;
                context.DrawLine(pen, new Point(x, 0), new Point(x, Bounds.Height));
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
