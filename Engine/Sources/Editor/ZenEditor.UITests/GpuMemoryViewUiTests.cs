using System.Threading;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.Threading;
using Xunit;
using ZenEditor.Diagnostics.GpuMemory;
using ZenEditor.Diagnostics.GpuMemory.Views;

namespace ZenEditor.UITests
{
    /// <summary>
    /// VRAM ビューの画面(GpuMemoryView.axaml)を実際に組み立て、Treemap のコントロールと VM の結線(注目している節・乗せた節)が
    /// 効くことを確かめる(XAML の結線の誤りは実行時に黙って外れるため)。振る舞い自体は ZenEditor.Tests の GpuMemoryViewTests。
    /// </summary>
    public sealed class GpuMemoryViewUiTests
    {
        private sealed class StaticSource : IGpuMemoryDumpSource
        {
            private readonly GpuMemorySnapshot _snapshot;

            public StaticSource(GpuMemorySnapshot snapshot) => _snapshot = snapshot;

            public string DumpDirectory => string.Empty;

            public Task<GpuMemoryDumpResult> CaptureAsync(CancellationToken cancellationToken = default) =>
                Task.FromResult(new GpuMemoryDumpResult(_snapshot, "memory.json", null));

            public Task<GpuMemoryDumpResult> LoadAsync(string path, CancellationToken cancellationToken = default) => CaptureAsync(cancellationToken);
        }

        private static GpuMemorySnapshot Snapshot()
        {
            const long mb = 1L << 20;
            return new GpuMemorySnapshot
            {
                CapturedAt = "2026-10-08T00:00:00",
                FrameIndex = 1,
                Backend = "null",
                OsBudgetBytes = 1000 * mb,
                OsUsageBytes = 300 * mb,
                Categories = new[] { new GpuMemoryCategory("buffer", "buffer", 200 * mb, 1) },
                Blocks = new GpuMemoryBlocks(200 * mb, 200 * mb, 0, 0, 0, 100 * mb, 1, 0, 0),
                AccountedBytes = 300 * mb,
                UnaccountedBytes = 0,
                Textures = new GpuMemoryResource[0],
                Buffers = new[] { new GpuMemoryResource("Pool", "buffer", 200 * mb, string.Empty) },
                TransientHeaps = new[] { new GpuMemoryTransientHeap(0, 100 * mb, 60 * mb, 0, 0) },
                TransientTextures = new GpuMemoryTransientTexture[0],
                StreamedTextures = new GpuMemoryStreamedTexture[0],
            };
        }

        [AvaloniaFact]
        public async Task View_BindsTreemapToFocusAndHover()
        {
            var vm = new GpuMemoryViewModel(new StaticSource(Snapshot()));
            var view = new GpuMemoryView { DataContext = vm };
            var window = new Window { Content = view, Width = 1000, Height = 700 };
            window.Show();
            await vm.CaptureCommand.ExecuteAsync(null);
            Dispatcher.UIThread.RunJobs();

            TreemapView? treemap = view.FindControl<TreemapView>("Treemap");
            Assert.NotNull(treemap);
            Assert.Same(vm.Focus, treemap!.FocusNode); // VM → コントロール
            Assert.True(treemap.Bounds.Width > 100 && treemap.Bounds.Height > 100);

            GpuMemoryNode first = vm.Root!.Children[0];
            treemap.Hovered = first; // コントロール → VM(双方向)
            Dispatcher.UIThread.RunJobs();
            Assert.Same(first, vm.Hovered);
            Assert.Contains(first.Name, vm.HoverText);

            vm.ActivateCommand.Execute(first);
            Dispatcher.UIThread.RunJobs();
            Assert.Same(first, treemap.FocusNode); // クリックで入った節がコントロールへ届く

            window.Close();
        }
    }
}
