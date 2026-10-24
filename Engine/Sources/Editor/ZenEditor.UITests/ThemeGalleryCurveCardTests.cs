using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.App.Views;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;
using ZenEditor.Controls.Tracks;

namespace ZenEditor.UITests
{
    /// <summary>Theme Gallery の Timeline / Curve Editor カードが code-behind でサンプルを組み立て、ルーラとビューが時間軸を共有すること。</summary>
    public sealed class ThemeGalleryCurveCardTests
    {
        [AvaloniaFact]
        public void Gallery_Mounts_CurveCard_WithSharedViewport()
        {
            var view = new ThemeGalleryView();
            var window = new Window { Content = view, Width = 1200, Height = 900 };
            window.Show();
            window.UpdateLayout();

            var ruler = view.FindControl<TimeRuler>("GalleryRuler");
            var curves = view.FindControl<CurveEditorView>("GalleryCurves");
            Assert.NotNull(ruler);
            Assert.NotNull(curves);
            Assert.NotNull(curves!.State);
            Assert.Same(ruler!.Viewport, curves.State!.Time);
            Assert.Equal(3, curves.State.Tracks.Count);
            Assert.Equal(45, ruler.Playhead);
            Assert.True(curves.State.HasSelection);
            Assert.True(curves.State.IsSelected(new KeyRef(2, 2)), string.Join(",", curves.State.Selection));
            Assert.NotNull(curves.SelectedKeyBrush);
            Assert.NotNull(curves.HandleBrush);
            Assert.True(curves.State.ShowsHandles(2, curves.State.Tracks[2].Model.Keys[1], out _, out bool showOut) && showOut);
            Assert.True(curves.State.Time.PixelWidth > 1);
        }

        [AvaloniaFact]
        public void Gallery_Mounts_TrackCard_WithSharedViewportAndPlayhead()
        {
            var view = new ThemeGalleryView();
            var window = new Window { Content = view, Width = 1200, Height = 900 };
            window.Show();
            window.UpdateLayout();

            var ruler = view.FindControl<TimeRuler>("GalleryTrackRuler");
            var header = view.FindControl<TrackHeaderView>("GalleryTrackHeader");
            var area = view.FindControl<TrackAreaView>("GalleryTracks");
            var transport = view.FindControl<TransportBar>("GalleryTransport");
            Assert.NotNull(ruler);
            Assert.NotNull(header);
            Assert.NotNull(area);
            Assert.NotNull(transport);
            Assert.NotNull(area!.State);
            Assert.Same(area.State, header!.State);
            Assert.Same(ruler!.Viewport, area.State!.Time);
            Assert.Equal(3, area.State.Rows.Count);
            Assert.Equal(7, area.State.VisibleRows.Count);
            Assert.True(area.State.HasSelection);
            Assert.Equal(45, transport!.Playhead);
            transport.MoveTo(60);
            Assert.Equal(60, area.Playhead);
            Assert.Equal(60, ruler.Playhead);
        }
    }
}
