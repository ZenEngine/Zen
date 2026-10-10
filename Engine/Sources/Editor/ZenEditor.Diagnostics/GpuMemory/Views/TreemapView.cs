using System;
using System.Collections.Generic;
using System.Globalization;
using System.Windows.Input;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Media;

namespace ZenEditor.Diagnostics.GpuMemory.Views
{
    /// <summary>
    /// VRAM ビューの Treemap を描くコントロール。配置とヒットテストは <see cref="GpuMemoryTreemap"/>(純関数)が持ち、ここは
    /// 描画とポインタの受け渡しだけをする。VM とは FocusNode(入力)・Hovered(双方向)・ActivateCommand(クリック)で繋ぐ。
    /// </summary>
    public sealed class TreemapView : Control
    {
        public static readonly StyledProperty<GpuMemoryNode?> FocusNodeProperty =
            AvaloniaProperty.Register<TreemapView, GpuMemoryNode?>(nameof(FocusNode));

        public static readonly StyledProperty<GpuMemoryNode?> HoveredProperty =
            AvaloniaProperty.Register<TreemapView, GpuMemoryNode?>(nameof(Hovered),
                defaultBindingMode: Avalonia.Data.BindingMode.TwoWay);

        public static readonly StyledProperty<GpuMemoryNode?> SelectedProperty =
            AvaloniaProperty.Register<TreemapView, GpuMemoryNode?>(nameof(Selected));

        public static readonly StyledProperty<ICommand?> ActivateCommandProperty =
            AvaloniaProperty.Register<TreemapView, ICommand?>(nameof(ActivateCommand));

        private static readonly Typeface LabelTypeface = new(FontFamily.Default);
        private static readonly IBrush BackgroundBrush = new SolidColorBrush(Color.FromRgb(0x15, 0x17, 0x1A));
        private static readonly IPen GroupPen = new Pen(new SolidColorBrush(Color.FromRgb(0x0B, 0x0C, 0x0E)), 1);
        private static readonly IPen HoverPen = new Pen(Brushes.White, 2);
        private static readonly IPen SelectedPen = new Pen(new SolidColorBrush(Color.FromRgb(0xFF, 0xD0, 0x40)), 2);
        private static readonly IBrush LabelBrush = new SolidColorBrush(Color.FromArgb(0xE6, 0xFF, 0xFF, 0xFF));
        private static readonly IBrush HeaderBrush = new SolidColorBrush(Color.FromArgb(0x60, 0x00, 0x00, 0x00));

        private IReadOnlyList<TreemapItem> _items = Array.Empty<TreemapItem>();
        private GpuMemoryNode? _layoutFocus;
        private Size _layoutSize;

        static TreemapView()
        {
            AffectsRender<TreemapView>(FocusNodeProperty, HoveredProperty, SelectedProperty);
        }

        /// <summary>注目している節(この中を描く)。</summary>
        public GpuMemoryNode? FocusNode
        {
            get => GetValue(FocusNodeProperty);
            set => SetValue(FocusNodeProperty, value);
        }

        public GpuMemoryNode? Hovered
        {
            get => GetValue(HoveredProperty);
            set => SetValue(HoveredProperty, value);
        }

        public GpuMemoryNode? Selected
        {
            get => GetValue(SelectedProperty);
            set => SetValue(SelectedProperty, value);
        }

        public ICommand? ActivateCommand
        {
            get => GetValue(ActivateCommandProperty);
            set => SetValue(ActivateCommandProperty, value);
        }

        protected override void OnPointerMoved(PointerEventArgs e)
        {
            base.OnPointerMoved(e);
            Point p = e.GetPosition(this);
            GpuMemoryNode? hit = GpuMemoryTreemap.HitTest(EnsureLayout(), p.X, p.Y);
            if (!ReferenceEquals(hit, Hovered))
            {
                Hovered = hit;
            }
        }

        protected override void OnPointerExited(PointerEventArgs e)
        {
            base.OnPointerExited(e);
            Hovered = null;
        }

        protected override void OnPointerPressed(PointerPressedEventArgs e)
        {
            base.OnPointerPressed(e);
            if (!e.GetCurrentPoint(this).Properties.IsLeftButtonPressed)
            {
                return;
            }
            Point p = e.GetPosition(this);
            GpuMemoryNode? hit = GpuMemoryTreemap.HitTest(EnsureLayout(), p.X, p.Y);
            if (hit != null && ActivateCommand?.CanExecute(hit) == true)
            {
                ActivateCommand.Execute(hit);
                e.Handled = true;
            }
        }

        public override void Render(DrawingContext context)
        {
            context.FillRectangle(BackgroundBrush, new Rect(Bounds.Size));
            foreach (TreemapItem item in EnsureLayout())
            {
                var rect = new Rect(item.Rect.X, item.Rect.Y, item.Rect.Width, item.Rect.Height);
                context.FillRectangle(FillFor(item.Node.Kind, item.Depth), rect);
                context.DrawRectangle(null, GroupPen, rect);
                if (item.HasLabelStrip)
                {
                    var header = new Rect(rect.X, rect.Y, rect.Width, GpuMemoryTreemap.HeaderHeight);
                    context.FillRectangle(HeaderBrush, header);
                    DrawLabel(context, $"{item.Node.Name}  {GpuMemoryFormat.Bytes(item.Node.Bytes)}", header.Deflate(new Thickness(4, 1, 2, 0)), 11);
                }
                else if (rect.Width > 40 && rect.Height > 18)
                {
                    DrawLabel(context, $"{item.Node.Name}\n{GpuMemoryFormat.Bytes(item.Node.Bytes)}", rect.Deflate(4), 11);
                }
            }
            DrawOutline(context, Selected, SelectedPen);
            DrawOutline(context, Hovered, HoverPen);
        }

        private IReadOnlyList<TreemapItem> EnsureLayout()
        {
            if (!ReferenceEquals(_layoutFocus, FocusNode) || _layoutSize != Bounds.Size)
            {
                _layoutFocus = FocusNode;
                _layoutSize = Bounds.Size;
                _items = GpuMemoryTreemap.Layout(FocusNode, new TreemapRect(0, 0, Bounds.Width, Bounds.Height));
            }
            return _items;
        }

        private void DrawOutline(DrawingContext context, GpuMemoryNode? node, IPen pen)
        {
            if (node == null)
            {
                return;
            }
            foreach (TreemapItem item in _items)
            {
                if (ReferenceEquals(item.Node, node))
                {
                    context.DrawRectangle(null, pen, new Rect(item.Rect.X + 1, item.Rect.Y + 1,
                        Math.Max(0, item.Rect.Width - 2), Math.Max(0, item.Rect.Height - 2)));
                    return;
                }
            }
        }

        private static void DrawLabel(DrawingContext context, string text, Rect area, double size)
        {
            if (area.Width <= 4 || area.Height <= 4)
            {
                return;
            }
            var formatted = new FormattedText(text, CultureInfo.CurrentUICulture, FlowDirection.LeftToRight, LabelTypeface, size, LabelBrush)
            {
                MaxTextWidth = area.Width,
                MaxTextHeight = area.Height,
                Trimming = TextTrimming.CharacterEllipsis,
            };
            using (context.PushClip(area))
            {
                context.DrawText(formatted, area.TopLeft);
            }
        }

        // 種類ごとの色(深い段ほど少し明るく = 入れ子の境界が読める)。
        private static IBrush FillFor(GpuMemoryNodeKind kind, int depth)
        {
            Color color = kind switch
            {
                GpuMemoryNodeKind.ReadOnlyTexture => Color.FromRgb(0x2F, 0x6F, 0xB5),
                GpuMemoryNodeKind.GpuWrittenTexture => Color.FromRgb(0x7A, 0x4F, 0xB0),
                GpuMemoryNodeKind.Buffer => Color.FromRgb(0x3E, 0x8E, 0x5A),
                GpuMemoryNodeKind.UploadReadback => Color.FromRgb(0x2E, 0x8A, 0x8A),
                GpuMemoryNodeKind.AccelStruct => Color.FromRgb(0xB0, 0x72, 0x2E),
                GpuMemoryNodeKind.TransientHeap => Color.FromRgb(0x8A, 0x3B, 0x3B),
                GpuMemoryNodeKind.TransientPeak => Color.FromRgb(0xC0, 0x4A, 0x4A),
                GpuMemoryNodeKind.TransientUnused => Color.FromRgb(0x5A, 0x3A, 0x3A),
                GpuMemoryNodeKind.StreamingTiles => Color.FromRgb(0x2C, 0x9C, 0xC4),
                GpuMemoryNodeKind.FreeInBlocks => Color.FromRgb(0x44, 0x48, 0x4D),
                GpuMemoryNodeKind.Unaccounted => Color.FromRgb(0x30, 0x33, 0x37),
                GpuMemoryNodeKind.Other => Color.FromRgb(0x50, 0x55, 0x5C),
                _ => Color.FromRgb(0x26, 0x2A, 0x2F),
            };
            byte lift = (byte)Math.Min(40, (depth - 1) * 14);
            return new SolidColorBrush(Color.FromRgb(
                (byte)Math.Min(255, color.R + lift), (byte)Math.Min(255, color.G + lift), (byte)Math.Min(255, color.B + lift)));
        }
    }
}
