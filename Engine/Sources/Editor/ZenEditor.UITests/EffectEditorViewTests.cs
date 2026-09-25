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
using ZenEditor.Mathematics;

namespace ZenEditor.UITests
{
    /// <summary>
    /// Effect エディタのビューをヘッドレス窓に載せ、スタックの行・選択 → 詳細・パラメータ編集の Undo・診断の印・指標の反映を検証する。
    /// 編集ロジックは Tests/EffectDocumentTests 側。プレビュー(ランタイム)はここでは結ばない(指標の VM だけ差し込む)。
    /// </summary>
    public sealed class EffectEditorViewTests
    {
        private static readonly EffectModuleLibrary Library = EffectModuleLibrary.Load();

        private static (EffectEditorViewModel Vm, EffectEditorView View, Window Window) Mount(EffectAsset asset)
        {
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            services.AddSingleton<IContentMount>(new ContentMount(new List<PathPair>()));
            ServiceProvider provider = services.BuildServiceProvider();
            var vm = new EffectEditorViewModel(provider.GetRequiredService<IAssetManager>());
            vm.SetDocument(new ZenEditor.Effect.Editing.EffectDocument(asset, Library), AssetId.New(), "/Game/FX/FX_Test");

            var view = new EffectEditorView { DataContext = vm };
            var window = new Window { Content = view, Width = 1400, Height = 800 };
            window.Show();
            window.UpdateLayout();
            return (vm, view, window);
        }

        [AvaloniaFact]
        public void Stack_ShowsLanesAndModulesPerPart()
        {
            (EffectEditorViewModel vm, EffectEditorView view, _) = Mount(EffectPresets.Debris());
            Assert.Equal("FX_Test", vm.TabTitle);
            Assert.IsType<EffectRootNode>(vm.Stack[0]);
            Assert.Equal(new[] { "Debris", "HitSparks" }, vm.Stack.OfType<EffectPartNode>().Select(p => p.Title));
            EffectPart debris = vm.Document!.Asset.Parts[0];
            IEnumerable<EffectLaneNode> lanes = vm.Stack.OfType<EffectLaneNode>().Where(l => l.Part == debris);
            Assert.Equal(new[] { EffectLane.Spawn, EffectLane.Init, EffectLane.Update, EffectLane.Evaluate, EffectLane.Look },
                lanes.Select(l => l.Lane));
            Assert.Equal(debris.Behavior.Count, vm.Stack.OfType<EffectModuleNode>().Count(m => m.Part == debris));
            Assert.Equal(vm.Stack.Count, view.FindControl<ListBox>("StackList")!.ItemCount);
            Assert.Equal("OK", vm.DiagnosticsSummary);
        }

        [AvaloniaFact]
        public void SelectingModule_ShowsParams_EditIsUndoable()
        {
            (EffectEditorViewModel vm, _, _) = Mount(EffectPresets.Sparks());
            EffectModuleNode drag = vm.Stack.OfType<EffectModuleNode>().First(m => m.Instance.Module == "Zen.Drag");
            vm.SelectedNode = drag;
            EffectModuleDetails details = Assert.IsType<EffectModuleDetails>(vm.Details);
            EffectParamEditor param = Assert.Single(details.Params);
            double before = param.X;

            param.X = before + 1.0;
            Assert.True(vm.IsDirty);
            Assert.Equal((float)(before + 1.0), drag.Instance.Params.Single(p => p.Name == "drag").Value.X);

            vm.UndoEditCommand.Execute(null);
            Assert.Equal(before, ((EffectModuleDetails)vm.Details!).Params[0].X, 5);
            vm.RedoEditCommand.Execute(null);
            Assert.Equal(before + 1.0, ((EffectModuleDetails)vm.Details!).Params[0].X, 5);
        }

        [AvaloniaFact]
        public void AddAndRemoveModule_RebuildsStack_KeepsSelection()
        {
            (EffectEditorViewModel vm, _, _) = Mount(EffectPresets.Sparks());
            EffectLaneNode init = vm.Stack.OfType<EffectLaneNode>().First(l => l.Lane == EffectLane.Init);
            int before = vm.Stack.OfType<EffectModuleNode>().Count();
            vm.AddModule(init, "Zen.InitialRotation");
            Assert.Equal(before + 1, vm.Stack.OfType<EffectModuleNode>().Count());
            EffectModuleNode added = Assert.IsType<EffectModuleNode>(vm.SelectedNode);
            Assert.Equal("Zen.InitialRotation", added.Instance.Module);

            vm.RemoveSelectedCommand.Execute(null);
            Assert.Equal(before, vm.Stack.OfType<EffectModuleNode>().Count());
            vm.UndoEditCommand.Execute(null);
            Assert.Equal(before + 1, vm.Stack.OfType<EffectModuleNode>().Count());
        }

        [AvaloniaFact]
        public void UnknownModule_IsMarkedWithError()
        {
            EffectAsset asset = EffectPresets.Sparks();
            asset.Parts[0].Behavior.Add(EffectPresets.Module("T.DoesNotExist"));
            (EffectEditorViewModel vm, _, _) = Mount(asset);
            EffectModuleNode unknown = vm.Stack.OfType<EffectModuleNode>().Single(m => m.Instance.Module == "T.DoesNotExist");
            Assert.True(unknown.HasError);
            Assert.Contains(vm.Stack, n => n is EffectLaneNode { Lane: EffectLane.Unknown });
            Assert.Contains(vm.Diagnostics, d => d.IsError);
        }

        [AvaloniaFact]
        public void PreviewStats_FillRowsAndFlagProblems()
        {
            (EffectEditorViewModel vm, _, _) = Mount(EffectPresets.Debris());
            vm.Preview = new EffectPreviewViewModel();
            Assert.Equal(new[] { "Debris", "HitSparks" }, vm.Preview.Parts.Select(p => p.Name));
            Assert.Single(vm.Preview.Channels);
            Assert.NotEmpty(vm.Preview.Parts[0].Memory);

            vm.Preview.Apply(1.5f, 2,
                new[]
                {
                    new EffectPartStatsSample(256, 256, 40, 0, 256, true, false),
                    new EffectPartStatsSample(512, 10, 80, 3, 30, true, true),
                },
                new[] { new EffectChannelStatsSample(300, 44, 0) });
            Assert.Equal("256 / 256", vm.Preview.Parts[0].Alive);
            Assert.Contains("hit max particles", vm.Preview.Parts[0].Problems);
            Assert.Contains("NaN", vm.Preview.Parts[1].Problems);
            Assert.Contains("outside bounds", vm.Preview.Parts[1].Problems);
            Assert.True(vm.Preview.Channels[0].HasProblems);
            Assert.Contains("restarted 2", vm.Preview.Time);
        }

        [AvaloniaFact]
        public void TextTab_ApplyReplacesContent()
        {
            (EffectEditorViewModel vm, _, _) = Mount(EffectPresets.Sparks());
            vm.Text = vm.Text.Replace("capacity = 512", "capacity = 32");
            vm.ApplyTextCommand.Execute(null);
            Assert.Equal(32, vm.Document!.Asset.Parts[0].Capacity);
            Assert.Equal("32 max", vm.Stack.OfType<EffectPartNode>().First().Summary);
            vm.UndoEditCommand.Execute(null);
            Assert.NotEqual(32, vm.Document.Asset.Parts[0].Capacity);
        }
    }
}
