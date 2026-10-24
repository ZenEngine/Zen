using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;
using ZenEditor.Controls.Tracks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Sequence;
using ZenEditor.SequenceEditor.Document;
using ZenEditor.SequenceEditor.ViewModels;
using ZenEditor.SequenceEditor.Views;

namespace ZenEditor.UITests
{
    /// <summary>
    /// Sequence エディタのビューをヘッドレス窓に載せ、VM → コントロールの結線(共有 TimeViewport・行ツリー・再生バーの範囲・
    /// カーブエディタのフォーカス連動・Undo)を検証する。編集ロジックは Tests/SequenceDocumentTests 側。
    /// </summary>
    public sealed class SequenceEditorViewTests
    {
        private static (SequenceEditorViewModel Vm, SequenceEditorView View, Window Window) Mount()
        {
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            services.AddSingleton<IContentMount>(new ContentMount(new List<PathPair>()));
            ServiceProvider provider = services.BuildServiceProvider();
            var vm = new SequenceEditorViewModel(
                provider.GetRequiredService<IAssetManager>(),
                provider.GetRequiredService<IAssetRegistry>(),
                provider.GetRequiredService<IAssetTypeRegistry>());

            var asset = new SequenceAsset { Duration = 90 };
            var hero = new SequenceBinding { Id = System.Guid.NewGuid(), Name = "Hero", BindingGuid = System.Guid.NewGuid() };
            asset.Bindings.Add(hero);
            var transform = new SequenceTransformTrack { Binding = hero.Id };
            transform.EnsureChannels();
            transform.Channels[0].Keys.Add(new SequenceKey { Tick = 30, Value = 1 });
            asset.TransformTracks.Add(transform);
            asset.EventTracks.Add(new SequenceEventTrack { Binding = hero.Id, Keys = { new SequenceEventKey { Tick = 45, Name = "Hit" } } });
            vm.SetAsset(asset, AssetId.New(), "/Game/Cutscenes/Intro");

            var view = new SequenceEditorView { DataContext = vm };
            var window = new Window { Content = view, Width = 1200, Height = 700 };
            window.Show();
            window.UpdateLayout();
            return (vm, view, window);
        }

        [AvaloniaFact]
        public void View_WiresControlsToDocument()
        {
            (SequenceEditorViewModel vm, SequenceEditorView view, _) = Mount();
            var ruler = view.FindControl<TimeRuler>("Ruler");
            var header = view.FindControl<TrackHeaderView>("Header");
            var area = view.FindControl<TrackAreaView>("Area");
            var transport = view.FindControl<TransportBar>("Transport");
            var curves = view.FindControl<CurveEditorView>("CurveView");
            Assert.NotNull(vm.Document);
            Assert.Same(vm.Document!.Time, ruler!.Viewport);
            Assert.Same(vm.Document.Tracks, header!.State);
            Assert.Same(vm.Document.Tracks, area!.State);
            Assert.Same(vm.Document.Curves, curves!.State);
            Assert.Equal(90, transport!.RangeEnd);
            Assert.Equal("Intro", vm.TabTitle);
            Assert.Equal(new[] { "Camera Cuts", "Hero" }, vm.Document.Tracks.Rows.Select(r => r.Name));
            Assert.Equal(new[] { "Transform", "Events" }, vm.Document.Tracks.Rows[1].Children.Select(r => r.Name));
            Assert.True(vm.Document.Time.PixelWidth > 100);
        }

        [AvaloniaFact]
        public void Playhead_IsSharedAcrossRulerAreaTransportAndCurves()
        {
            (SequenceEditorViewModel vm, SequenceEditorView view, _) = Mount();
            var transport = view.FindControl<TransportBar>("Transport")!;
            transport.MoveTo(40);
            Assert.Equal(40, vm.Playhead);
            Assert.Equal(40, view.FindControl<TimeRuler>("Ruler")!.Playhead);
            Assert.Equal(40, view.FindControl<TrackAreaView>("Area")!.Playhead);
            Assert.Equal(40, view.FindControl<CurveEditorView>("CurveView")!.Playhead);
            vm.Playhead = 12;
            Assert.Equal(12, transport.Playhead);
        }

        [AvaloniaFact]
        public void RowSelection_LoadsCurves_EditsPushUndoAndDirty()
        {
            (SequenceEditorViewModel vm, _, _) = Mount();
            SequenceDocument doc = vm.Document!;
            TrackRow transform = doc.Tracks.Rows[1].Children[0];
            doc.Tracks.SelectRow(transform);
            Assert.Equal(9, doc.Curves.Tracks.Count);

            Assert.False(vm.Undo.CanUndo);
            doc.AddVisibilityTrack(((BindingRowTag)doc.Tracks.Rows[1].Tag!).Binding!);
            Assert.True(vm.Undo.CanUndo);
            Assert.True(vm.IsDirty);
            Assert.Equal(3, doc.Tracks.Rows[1].Children.Count);
            vm.Undo.Undo();
            Assert.Equal(2, doc.Tracks.Rows[1].Children.Count);
            vm.Undo.Redo();
            Assert.Equal(3, doc.Tracks.Rows[1].Children.Count);

            IReadOnlyList<RowMenuItem> menu = vm.BuildRowMenu(doc.Tracks.Rows[1]);
            Assert.Contains(menu, m => m.Header == "Add Animation Track");
            Assert.DoesNotContain(menu, m => m.Header == "Add Transform Track"); // 既にある
            Assert.Contains(menu, m => m.Header == "Remove Binding");
        }
    }
}
