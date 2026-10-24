using System;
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
    /// プレビューの Hide / Solo(EffectSystem.md §6 段階 B): Part / 参照の行の印が保存されない作業状態を切り替え、
    /// cook 産物の Part 番号ごとの「隠す」印になる(Solo は他を全部隠す)。Part の有効 / 無効(保存される)とは別。
    /// </summary>
    public class EffectPreviewVisibilityTests
    {
        private static readonly EffectModuleLibrary Library = EffectModuleLibrary.Load();

        private static (EffectEditorViewModel Vm, EffectEditorView View) Mount(EffectAsset asset)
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
            return (vm, view);
        }

        [AvaloniaFact]
        public void HideAndSolo_AreWorkingState_AndBecomeAMaskOverTheCookedParts()
        {
            EffectAsset asset = EffectPresets.MovingSmoke();
            asset.Parts.Add(EffectPresets.Sparks().Parts[0]);
            (EffectEditorViewModel vm, _) = Mount(asset);
            List<EffectPartNode> parts = vm.Stack.OfType<EffectPartNode>().ToList();
            Assert.Equal(2, parts.Count);
            Assert.Equal(2, vm.PartOwners.Count);
            Assert.Empty(vm.Visibility.Mask(vm.PartOwners)); // 何もしていない = 空(全部描く)

            int changed = 0;
            vm.Visibility.Changed += () => changed++;
            parts[0].IsHidden = true;
            Assert.Equal(new byte[] { 1, 0 }, vm.Visibility.Mask(vm.PartOwners));
            Assert.True(vm.Document!.Asset.Parts[0].Enabled); // 保存される有効 / 無効は変わらない
            Assert.False(vm.IsDirty);

            parts[1].IsSolo = true; // Solo = これだけ
            Assert.Equal(new byte[] { 1, 0 }, vm.Visibility.Mask(vm.PartOwners));
            parts[0].IsHidden = false;
            Assert.Equal(new byte[] { 1, 0 }, vm.Visibility.Mask(vm.PartOwners)); // Solo が他を隠す
            Assert.True(parts[1].IsSolo);
            parts[1].IsSolo = false;
            Assert.Empty(vm.Visibility.Mask(vm.PartOwners));
            Assert.Equal(4, changed);

            // 印の番号は解析結果(cook 産物)の Part の並び。
            vm.Visibility.SetHidden(asset.Parts[1].Id, true);
            Assert.Equal(new byte[] { 0, 1 }, vm.Visibility.Mask(vm.PartOwners));
        }

        [AvaloniaFact]
        public void MeshRenderer_CanBeAdded_AndShowsMeshDetails()
        {
            EffectAsset asset = EffectPresets.MovingSmoke();
            asset.Parts[0].Renderers.Add(new EffectRenderer { Kind = EffectRendererKind.Mesh }); // メッシュ未指定
            (EffectEditorViewModel vm, _) = Mount(asset);
            Assert.Contains(vm.Diagnostics, d => d.Message.Contains("メッシュがありません")); // 開いた時点の検査で警告
            Assert.Contains(vm.Stack.OfType<EffectRendererNode>(), n => n.Title == "Mesh (no mesh)");

            EffectLaneNode look = vm.Stack.OfType<EffectLaneNode>().Single(l => l.Lane == EffectLane.Look);
            vm.AddRenderer(look, EffectRendererKind.Mesh);
            EffectRendererNode node = Assert.IsType<EffectRendererNode>(vm.SelectedNode);
            Assert.Equal(EffectRendererKind.Mesh, node.Renderer.Kind);
            var details = Assert.IsType<EffectRendererDetails>(vm.Details);
            Assert.Equal("Mesh", details.Header);
            details.Orientation = EffectMeshOrientation.Camera;
            Assert.Equal(EffectMeshOrientation.Camera, vm.Document!.Asset.Parts[0].Renderers[2].Orientation);
        }
    }
}
