using Avalonia.Controls;

namespace ZenEditor.Diagnostics.GpuMemory.Views
{
    /// <summary>VRAM ビュー(<see cref="GpuMemoryViewModel"/> の表示)。振る舞いは VM と <see cref="TreemapView"/> にある。</summary>
    public partial class GpuMemoryView : UserControl
    {
        public GpuMemoryView()
        {
            InitializeComponent();
        }
    }
}
