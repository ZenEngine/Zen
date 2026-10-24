using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Effect;
using ZenEditor.Effect.Modules;
using ZenEditor.EffectEditor.ViewModels;
using ZenEditor.EffectEditor.Views;

namespace ZenEditor.UITests
{
    /// <summary>
    /// Look 欄 = Renderer の行(EffectSystem.md §3-2 / §6): 欄の「+」で Sprite を足す、行の有効 / 無効、▲▼ = 描画順、
    /// ✕ は最後の 1 つを残す、選ぶと右の詳細が Renderer になる。
    /// </summary>
    public class EffectRendererStackTests
    {
        private static readonly EffectModuleLibrary Library = EffectModuleLibrary.Load();

        private static (EffectEditorViewModel Vm, EffectEditorView View, Window Window) Mount(EffectAsset asset)
        {
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            services.AddSingleton<IContentMount>(new ContentMount(new List<PathPair>()));
            ServiceProvider provider = services.BuildServiceProvider();
            var vm = new EffectEditorViewModel(provider.GetRequiredService<IAssetManager>(), new ZenEditor.DetailPanel.PropertyEditorRegistry(),
                detailCustomizations: new EffectDetailCustomizations());
            vm.SetDocument(new ZenEditor.Effect.Editing.EffectDocument(asset, Library), AssetId.New(), "/Game/FX/FX_Test");
            var view = new EffectEditorView { DataContext = vm };
            var window = new Window { Content = view, Width = 1400, Height = 900 };
            window.Show();
            window.UpdateLayout();
            return (vm, view, window);
        }

        [AvaloniaFact]
        public void LookLane_ListsRenderers_AddSelectsTheNewOne_RemoveKeepsTheLast()
        {
            (EffectEditorViewModel vm, _, _) = Mount(EffectPresets.MovingSmoke());
            EffectLaneNode look = vm.Stack.OfType<EffectLaneNode>().Single(l => l.Lane == EffectLane.Look);
            Assert.True(look.CanAdd);
            Assert.Equal(1, look.Count);
            Assert.Single(vm.Stack.OfType<EffectRendererNode>());

            vm.AddRenderer(look, EffectRendererKind.Sprite);
            EffectRendererNode added = Assert.IsType<EffectRendererNode>(vm.SelectedNode);
            Assert.Equal(2, vm.Stack.OfType<EffectRendererNode>().Count());
            Assert.Equal(2, vm.Stack.OfType<EffectLaneNode>().Single(l => l.Lane == EffectLane.Look).Count);
            Assert.IsType<EffectRendererDetails>(vm.Details);

            // 有効 / 無効は行のチェック(シミュレーションは続く = Part は有効のまま)。
            added.IsEnabled = false;
            Assert.False(vm.Document!.Asset.Parts[0].Renderers[1].Enabled);
            Assert.True(vm.Document.Asset.Parts[0].Enabled);

            // ▲ = 描画順を前へ。
            vm.MoveSelectedUpCommand.Execute(null);
            Assert.Equal(added.Renderer.Id, vm.Document.Asset.Parts[0].Renderers[0].Id);

            vm.RemoveSelectedCommand.Execute(null);
            Assert.Single(vm.Document.Asset.Parts[0].Renderers);
            vm.SelectedNode = vm.Stack.OfType<EffectRendererNode>().Single();
            vm.RemoveSelectedCommand.Execute(null); // 最後の 1 つは残る
            Assert.Single(vm.Document.Asset.Parts[0].Renderers);
            Assert.Single(vm.Stack.OfType<EffectRendererNode>());
        }

        [AvaloniaFact]
        public void RendererRow_ShowsAnEnableCheckBox()
        {
            (EffectEditorViewModel vm, EffectEditorView view, Window window) = Mount(EffectPresets.MovingSmoke());
            EffectRendererNode node = vm.Stack.OfType<EffectRendererNode>().Single();
            vm.SelectedNode = node;
            var list = view.FindControl<ListBox>("StackList")!;
            list.ScrollIntoView(node);
            window.UpdateLayout();
            ListBoxItem? item = list.ContainerFromItem(node) as ListBoxItem;
            Assert.NotNull(item);
            CheckBox box = Assert.Single(Avalonia.VisualTree.VisualExtensions.GetVisualDescendants(item!).OfType<CheckBox>());
            Assert.True(box.IsChecked);
            box.IsChecked = false;
            Assert.False(vm.Document!.Asset.Parts[0].Renderers[0].Enabled);
        }
    }
}
