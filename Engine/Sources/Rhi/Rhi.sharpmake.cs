
using Sharpmake;
using System.IO;

namespace Zen
{
    [Sharpmake.Generate]
    public class RhiProject : CommonProject
    {
        public RhiProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Rhi";
        }

        // Debug=DLL / 非Debug=モノリシックLib。
        protected override string ModuleApiName => "RHI";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");
            conf.AddPublicDependency<CoreProject>(target);
            conf.AddPublicDependency<OffsetAllocatorProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);

            // バックエンド実装(Private/D3D12・Private/Null)は選択された1つだけをビルドする。
            // D3D12 の .cpp は d3d12.h/dxgi を無条件 include するため、Null/Linux ビルドでは除外が必須。
            if (target.GraphicAPI != GraphicAPI.DirectX12)
            {
                conf.SourceFilesBuildExcludeRegex.Add(@"[\\/]D3D12[\\/]");
            }
            if (target.GraphicAPI != GraphicAPI.Null)
            {
                conf.SourceFilesBuildExcludeRegex.Add(@"[\\/]Null[\\/]");
            }
        }

        public override void ConfigureDirectX12(Configuration conf, CommonTarget target)
        {
            base.ConfigureDirectX12(conf, target);

            conf.AddPublicDependency<AgilitySDKProject>(target);
            // GPU メモリ確保(committed 経路)は D3D12MA に委譲する。DeviceD3D12.h が D3D12MemAlloc.h を
            // 公開ヘッダで include する(スロットが D3D12MA::Allocation を持つ)ため public 依存。
            conf.AddPublicDependency<D3D12MemoryAllocatorProject>(target);
            // PixProject(USE_PIX + WinPixEventRuntime.lib)は CommonProject.ConfigureWin64 が全 win64 モジュールへ供給。
            conf.LibraryFiles.Add("d3d12.lib");
            conf.LibraryFiles.Add("dxgi.lib");
            conf.LibraryFiles.Add("dxguid.lib");
        }
    }
}
