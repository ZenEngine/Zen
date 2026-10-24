using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.Media;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Controls.Curves;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Curve;
using ZenEditor.CurveEditor.ViewModels;
using ZenEditor.CurveEditor.Views;

namespace ZenEditor.UITests
{
    /// <summary>
    /// カーブ資産エディタのビューをヘッドレス窓に載せ、VM → カーブビュー/チャンネル見出し/色プレビューの結線と、
    /// 外挿変更の Undo を検証する。編集ロジックは Tests/CurveAssetDocumentTests 側。
    /// </summary>
    public sealed class CurveAssetEditorViewTests
    {
        private static (CurveAssetEditorViewModel Vm, CurveAssetEditorView View, Window Window) Mount(CurveAssetBase asset)
        {
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            services.AddSingleton<IContentMount>(new ContentMount(new List<PathPair>()));
            ServiceProvider provider = services.BuildServiceProvider();
            var vm = new CurveAssetEditorViewModel(provider.GetRequiredService<IAssetManager>());
            vm.SetAsset(asset, AssetId.New(), "/Game/Curves/C_Test");

            var view = new CurveAssetEditorView { DataContext = vm };
            var window = new Window { Content = view, Width = 1000, Height = 600 };
            window.Show();
            window.UpdateLayout();
            return (vm, view, window);
        }

        [AvaloniaFact]
        public void Float_BindsCurveViewAndSingleChannel()
        {
            (CurveAssetEditorViewModel vm, CurveAssetEditorView view, _) = Mount(CurveFloatAsset.CreateDefault());
            var curves = view.FindControl<CurveEditorView>("CurveView");
            Assert.Same(vm.Document!.Curves, curves!.State);
            Assert.Single(vm.ChannelItems);
            Assert.Equal("C_Test", vm.TabTitle);
            Assert.Equal("Curve Float", vm.KindText);
            Assert.False(view.FindControl<CurveColorPreview>("ColorPreview")!.IsVisible);
        }

        [AvaloniaFact]
        public void Vector_HasThreeChannelRows()
        {
            (CurveAssetEditorViewModel vm, CurveAssetEditorView view, _) = Mount(CurveVectorAsset.CreateDefault());
            Assert.Equal(new[] { "X", "Y", "Z" }, vm.ChannelItems.Select(c => c.Name));
            var list = view.FindControl<ItemsControl>("ChannelList");
            Assert.Equal(3, list!.ItemCount);
        }

        [AvaloniaFact]
        public void Color_ShowsPreviewStrip_WithEvaluatedColor()
        {
            (CurveAssetEditorViewModel vm, CurveAssetEditorView view, _) = Mount(CurveLinearColorAsset.CreateDefault());
            Assert.True(vm.IsColorCurve);
            Assert.True(view.FindControl<CurveColorPreview>("ColorPreview")!.IsVisible);
            Color start = CurveColorPreview.DisplayColorAt(vm.Document!, 0);
            Color end = CurveColorPreview.DisplayColorAt(vm.Document!, 1);
            Assert.Equal(Color.FromArgb(255, 0, 0, 0), start);
            Assert.Equal(Color.FromArgb(255, 255, 255, 255), end);
        }

        [AvaloniaFact]
        public void ExtrapolationChange_IsUndoable_AndSyncsRow()
        {
            (CurveAssetEditorViewModel vm, _, _) = Mount(CurveVectorAsset.CreateDefault());
            CurveChannelItem y = vm.ChannelItems[1];
            y.PostExtrapolation = CurveExtrapolation.Cycle;
            Assert.Equal(CurveExtrapolation.Cycle, vm.Document!.PostExtrapolationOf(1));
            Assert.True(vm.IsDirty);
            Assert.True(vm.Undo.CanUndo);

            vm.UndoEditCommand.Execute(null);
            Assert.Equal(CurveExtrapolation.Constant, vm.Document.PostExtrapolationOf(1));
            Assert.Equal(CurveExtrapolation.Constant, y.PostExtrapolation);
            vm.RedoEditCommand.Execute(null);
            Assert.Equal(CurveExtrapolation.Cycle, y.PostExtrapolation);
        }

        [AvaloniaFact]
        public void ContextMenu_WeightedTangents_TogglesAndIsUndoable()
        {
            (CurveAssetEditorViewModel vm, CurveAssetEditorView view, _) = Mount(CurveFloatAsset.CreateDefault());
            var curves = view.FindControl<CurveEditorView>("CurveView")!;
            CurveEditorState state = vm.Document!.Curves;
            CurveKey key = vm.Document.Channels[0].Keys[0];
            state.Select(new KeyRef(0, key.Id));
            (double x, double y) = state.KeyToPixel(0, key);

            MenuItem item = curves.CreateContextMenu(x, y).Items.OfType<MenuItem>().Single(m => (string?)m.Header == "Weighted Tangents");
            Assert.False(item.IsChecked);
            item.Command!.Execute(null);
            Assert.Equal(TangentWeight.Both, vm.Document.Channels[0].Keys[0].Weights);
            Assert.True(vm.Undo.CanUndo);

            vm.UndoEditCommand.Execute(null);
            Assert.Equal(TangentWeight.None, vm.Document.Channels[0].Keys[0].Weights);
        }

        [AvaloniaFact]
        public void Toolbar_TogglesSnapAndBox_AndRetimeIsOneUndo()
        {
            (CurveAssetEditorViewModel vm, CurveAssetEditorView view, Window window) = Mount(CurveFloatAsset.CreateDefault());
            var bar = view.FindControl<CurveEditorToolbar>("CurveToolbar")!;
            CurveEditorState state = vm.Document!.Curves;
            Assert.True(bar.TransformBoxToggle!.IsChecked);

            bar.ValueSnapToggle!.IsChecked = true;
            Assert.Equal(CurveEditorToolbar.DefaultValueSnapStep, state.ValueSnapStep);
            bar.ValueSnapToggle.IsChecked = false;
            Assert.Null(state.ValueSnapStep);
            bar.KeySnapToggle!.IsChecked = true;
            Assert.True(state.SnapToKeys);
            bar.TransformBoxToggle.IsChecked = false;
            Assert.False(state.ShowTransformBox);

            state.SelectAll();
            Assert.True(bar.RetimeButton!.IsEnabled);
            bar.RetimeFactorBox!.Value = 2;
            Assert.True(bar.ApplyRetime());
            Assert.Equal(new long[] { 0, 2000 }, vm.Document.Channels[0].Keys.Select(k => k.Tick));
            vm.UndoEditCommand.Execute(null);
            Assert.Equal(new long[] { 0, 1000 }, vm.Document.Channels[0].Keys.Select(k => k.Tick));
            window.UpdateLayout(); // 変形ボックスの描画経路を通す
        }

        [AvaloniaFact]
        public void VisibilityToggle_HidesTrack_WithoutUndo()
        {
            (CurveAssetEditorViewModel vm, _, _) = Mount(CurveVectorAsset.CreateDefault());
            vm.ChannelItems[0].IsVisible = false;
            Assert.False(vm.Document!.Curves.Tracks[0].IsVisible);
            Assert.False(vm.Undo.CanUndo);
        }

        [AvaloniaFact]
        public void ColorThumbnail_RendersOffTheUiThread_AndThePreviewStillWorks()
        {
            // サムネイルは背景スレッドで描く。以前は色の変換を CurveColorPreview から借りていて、背景スレッドが
            // この型を最初に触ると静的初期化子(SolidColorBrush = UI スレッド専用)が失敗し、以後エディタが開けなくなった。
            CurveLinearColorAsset asset = CurveLinearColorAsset.CreateDefault();
            var renderer = new ZenEditor.CurveEditor.Thumbnails.CurveThumbnailRenderer();
            var worker = System.Threading.Tasks.Task.Run(() => renderer.Render(asset));
            Assert.NotNull(worker.GetAwaiter().GetResult());
            System.Threading.Tasks.Task.Run(() =>
                System.Runtime.CompilerServices.RuntimeHelpers.RunClassConstructor(typeof(CurveColorPreview).TypeHandle)).GetAwaiter().GetResult();
            Assert.NotNull(new CurveColorPreview()); // UI スレッドで普通に作れる
        }
    }
}
