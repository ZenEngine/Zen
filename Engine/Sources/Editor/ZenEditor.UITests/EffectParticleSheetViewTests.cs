using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Headless.XUnit;
using Avalonia.VisualTree;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Inspect;
using ZenEditor.Effect.Modules;
using ZenEditor.EffectEditor.ViewModels;
using ZenEditor.EffectEditor.Views;

namespace ZenEditor.UITests
{
    /// <summary>
    /// 属性スプレッドシート(EffectSystem.md §6)の VM → ビューの結線: Pause / Particles / Capture が読み戻しを要求し、
    /// 届いた粒が選んだ Part の表(TreeDataGrid)になる。
    /// </summary>
    public class EffectParticleSheetViewTests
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
            vm.Preview = new EffectPreviewViewModel(); // 本体ではプレビューセッションが入れる

            var view = new EffectEditorView { DataContext = vm };
            var window = new Window { Width = 1400, Height = 900 };
            // TreeDataGrid のテーマは本番では App.axaml が取り込む(PropertyMatrixViewTests と同じ理由で窓に足す)。
            window.Styles.Add(new Avalonia.Markup.Xaml.Styling.StyleInclude(new Uri("avares://ZenEditor.UITests/"))
            {
                Source = new Uri("avares://Avalonia.Controls.TreeDataGrid/Themes/Fluent.axaml"),
            });
            window.Content = view;
            window.Show();
            Settle(window);
            return (vm, view, window);
        }

        private static void Settle(Window window)
        {
            for (int i = 0; i < 3; i++)
            {
                Avalonia.Threading.Dispatcher.UIThread.RunJobs();
                window.UpdateLayout();
            }
        }

        /// <summary>解析結果と同じ寸法の生データ(値は 0。粒の置き場所だけ指定)。</summary>
        private static EffectParticleSnapshot SnapshotFor(IReadOnlyList<EffectPartPlan> plans, params uint[][] slotsPerPart) =>
            new(12, 0.5f, plans.Select((plan, i) => new EffectParticleSnapshotPart((uint)plan.Capacity,
                (uint)slotsPerPart[i].Length, slotsPerPart[i], new byte[plan.ParticleBufferBytes], new byte[plan.DisplayBufferBytes], false)).ToList());

        [AvaloniaFact]
        public void PauseParticlesAndCapture_RequestSnapshots()
        {
            (EffectEditorViewModel vm, _, _) = Mount(EffectPresets.MovingSmoke());
            EffectPreviewViewModel preview = vm.Preview!;
            int sent = 0;
            preview.StateChanged += () => sent++;

            uint seq = preview.SnapshotSeq;
            preview.Paused = true; // 止めた瞬間を読む
            Assert.Equal(seq + 1, preview.SnapshotSeq);
            preview.Paused = false; // 再開は読まない
            Assert.Equal(seq + 1, preview.SnapshotSeq);
            preview.ShowParticles = true; // 表を出したら今を読む
            Assert.Equal(seq + 2, preview.SnapshotSeq);
            preview.CaptureCommand.Execute(null);
            Assert.Equal(seq + 3, preview.SnapshotSeq);
            Assert.Equal(4, sent); // どれもランタイムへ状態を送る
        }

        [AvaloniaFact]
        public void Snapshot_BecomesATable_ForTheSelectedPart()
        {
            (EffectEditorViewModel vm, EffectEditorView view, Window window) = Mount(EffectPresets.MovingSmoke());
            EffectPreviewViewModel preview = vm.Preview!;
            preview.ShowParticles = true;
            Settle(window);
            Assert.True(view.FindControl<Border>("ParticleSheet")!.IsVisible);

            IReadOnlyList<EffectPartPlan> plans = vm.Particles.Plans;
            Assert.Equal(vm.Document!.Asset.Parts.Count, plans.Count);
            Assert.Equal(vm.Document.Asset.Parts.Select(p => p.Name), vm.Particles.PartNames);
            uint[][] slots = plans.Select((_, i) => Enumerable.Range(0, 3 + i).Select(k => (uint)k).ToArray()).ToArray();
            preview.ApplySnapshot(SnapshotFor(plans, slots));
            Settle(window);

            Assert.NotNull(vm.Particles.Source);
            Assert.Equal(3, vm.Particles.Sheet!.Rows.Count);
            Assert.Contains("3 alive", vm.Particles.Summary);
            var grid = view.FindControl<TreeDataGrid>("ParticleGrid")!;
            Assert.Same(vm.Particles.Source, grid.Source);
            Assert.NotEmpty(grid.GetVisualDescendants().OfType<TreeDataGridRow>());
            // 列 = # + 属性の成分(Position は .x .y .z)
            Assert.Contains(Enumerable.Range(0, vm.Particles.Source!.Columns.Count), i => vm.Particles.Source.Columns[i].Header?.ToString() == "Position.x");

            if (plans.Count > 1)
            {
                vm.Particles.SelectedPart = 1;
                Assert.Equal(4, vm.Particles.Sheet!.Rows.Count);
            }
        }

        [AvaloniaFact]
        public void StaleSnapshot_ShowsTheProblem_InsteadOfATable()
        {
            (EffectEditorViewModel vm, _, _) = Mount(EffectPresets.MovingSmoke());
            IReadOnlyList<EffectPartPlan> plans = vm.Particles.Plans;
            EffectParticleSnapshot snapshot = SnapshotFor(plans, plans.Select(_ => new uint[] { 0 }).ToArray());
            // ランタイムが別の版(容量違い)を流している
            var stale = snapshot with { Parts = snapshot.Parts.Select(p => p with { Capacity = p.Capacity + 8 }).ToList() };
            vm.Preview!.ApplySnapshot(stale);
            Assert.True(vm.Particles.HasProblem);
            Assert.Null(vm.Particles.Source);
        }
    }
}
