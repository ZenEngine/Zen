using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.Diagnostics
{
    /// <summary>
    /// 診断ツール(ランタイム連携)の貢献を登録するモジュール。
    /// RenderGraph ダンプと VRAM ビュー。今後の GPU/フレーム診断ツールもここに集約する。
    /// </summary>
    [Module(ModuleKind.Editor)]
    public sealed class DiagnosticsModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, RenderGraphDumpContribution>();
            // VRAM ビュー(Tools > GPU Memory。Docs/Design/GpuMemoryView.md)。
            services.AddSingleton<GpuMemory.IGpuMemoryDumpSource, GpuMemory.RuntimeGpuMemoryDumpSource>();
            services.AddSingleton<IModuleContribution, GpuMemory.GpuMemoryContribution>();
        }
    }
}
