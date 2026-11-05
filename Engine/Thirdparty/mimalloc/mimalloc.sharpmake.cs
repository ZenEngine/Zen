using Sharpmake;
using System.IO;

namespace Zen
{
    // mimalloc 3.x プレビルド(ZenThirdparty で生成)。静的ライブラリ、malloc 上書き無し(MI_OVERRIDE=OFF)。
    //   - lib/win64/debug/mimalloc-debug.lib … /MDd、MI_DEBUG=INTERNAL(アサート+ガード)。Engine の Debug 構成が消費する。
    //   - lib/win64/release/mimalloc.lib     … /MD、NDEBUG。Engine の Profile/Retail が共用する。
    //   - include/mimalloc.h(+ mimalloc-stats.h 等)。#include <mimalloc.h> で使う。
    // 使い方: Engine は CRT の malloc/new を置き換えず、Core の Memory::Backend が mi_malloc/mi_free を呼ぶ
    // (CommonTarget.MemoryAllocator == Mimalloc のとき ZEN_MEMORY_BACKEND_MIMALLOC=1)。全モジュールの
    // operator new は Core の Memory::Allocate に集約されているため、Debug(DLL 構成)でも mimalloc の実体は Core 内の 1 つ。
    // 利用側(Core のみ)は conf.AddPrivateDependency<MimallocProject>(target) で参照する。
    [Sharpmake.Export]
    public class MimallocProject : CommonProject
    {
        public static readonly string MimallocRootPath = @"[project.SharpmakeCsPath]";

        public MimallocProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "mimalloc";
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

            conf.IncludeSystemPaths.Add(Path.Combine(MimallocRootPath, "include"));

            // Engine の Debug のみデバッグCRT(/MDd)。それ以外(Profile/Retail/Asan)は /MD の release を共用。
            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(MimallocRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add(target.Optimization == Optimization.Debug ? "mimalloc-debug.lib" : "mimalloc.lib");

            // mimalloc の Windows 依存(上流 CMake の mi_libraries と同じ)。
            conf.LibraryFiles.Add("psapi.lib");
            conf.LibraryFiles.Add("shell32.lib");
            conf.LibraryFiles.Add("user32.lib");
            conf.LibraryFiles.Add("advapi32.lib");
            conf.LibraryFiles.Add("bcrypt.lib");
        }
    }
}
