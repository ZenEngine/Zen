using Sharpmake;
using System.IO;

namespace Zen
{
    // D3D12 Memory Allocator(ZenThirdparty で生成したプレビルド)。Debug=/MDd, Release=/MD の 2 バリアント。
    //   - #include <D3D12MemAlloc.h> で使う。Windows SDK の d3d12.h でビルドしているが Agility SDK ヘッダと ABI 互換。
    //   - include/D3D12MemAlloc.natvis を同梱(デバッガ可視化。必要なら利用側プロジェクトに追加する)。
    // 利用側は conf.AddPublicDependency<D3D12MemoryAllocatorProject>(target) で参照する。
    [Sharpmake.Export]
    public class D3D12MemoryAllocatorProject : CommonProject
    {
        public static readonly string D3D12MemoryAllocatorRootPath = @"[project.SharpmakeCsPath]";

        public D3D12MemoryAllocatorProject()
        {
            // D3D12 専用。
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "D3D12MemoryAllocator";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            conf.IncludeSystemPaths.Add(Path.Combine(D3D12MemoryAllocatorRootPath, "include"));

            // Engine の Debug のみデバッグCRT(/MDd)。それ以外(Profile/Retail/Asan)は /MD の release を共用。
            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(D3D12MemoryAllocatorRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("D3D12MemoryAllocator.lib");

            // D3D12MemAlloc.cpp が参照するシステムライブラリ(Engine の RHI が既に持っていても重複は無害)。
            conf.LibraryFiles.Add("d3d12.lib");
            conf.LibraryFiles.Add("dxgi.lib");
            conf.LibraryFiles.Add("dxguid.lib");
        }
    }
}
