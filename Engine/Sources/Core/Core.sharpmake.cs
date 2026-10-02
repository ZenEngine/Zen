using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class CoreProject : CommonProject
    {
        public CoreProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Core";
            NatvisFiles.Add(@"[project.SharpmakeCsPath]\ZenCore.natvis");
        }

        // Debug=DLL(ZNCORE_API=export/import)、それ以外=Lib(モノリシック)。
        protected override string ModuleApiName => "CORE";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            // 出力種別(Lib/Dll)は CommonProject が構成で決める(ここでは固定しない)。

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");
            // Add precompiled header ZenPCH to speed up builds that include heavy headers
            conf.PrecompHeader = "ZenPCH.h";
            conf.PrecompSource = "Private/ZenPCH.cpp";

            // ThreadPool のワーカーキュー(moodycamel::ConcurrentQueue、ヘッダオンリー)。Private/ 内でしか include しない。
            conf.AddPrivateDependency<ConcurrentQueueProject>(target);

            // メモリバックエンド(CommonTarget.MemoryAllocator)。Mimalloc のとき Memory::Backend が mi_malloc/mi_free を呼ぶ
            // (Private/Memory/MemoryBackend.cpp)。実体は Core にだけリンクし、他モジュールは Memory::Allocate 経由で使う。
            if (target.MemoryAllocator == MemoryAllocator.Mimalloc)
            {
                conf.AddPrivateDependency<MimallocProject>(target);
            }

            // Tracy クライアントの実体は Core が持つ(状態は単一)。
            // Debug: Core.dll に同居させ、tracy シンボルを Core から export する。
            //   Core.dll が TracyProject.lib(TRACY_EXPORTS でコンパイル)をリンク → tracy API を Core.dll が export。
            //   ExportDefines(TRACY_IMPORTS) で全依存モジュールが Core.dll の tracy を dllimport する。
            //   → 計装する各モジュールは Core 依存だけで tracy が解決し、別途 Tracy 依存は不要。実体も1個に保たれる。
            // Profile: Core は静的 Lib。Tracy の Lib も Core の依存として EXE へリンクされる(export / import は不要)。
            if (IsProfilerEnabled(target))
            {
                conf.AddPrivateDependency<TracyProject>(target);
            }
            if (IsProfilerEnabled(target) && target.Optimization == Optimization.Debug)
            {
                conf.ExportDefines.Add("TRACY_IMPORTS");
                // 静的Lib のオブジェクトは参照されないとリンクされず dllexport も効かない。
                // Core.dll が tracy の全シンボル(GetProfiler/rpmalloc 等の内部含む)を確実に取り込み export
                // するため、Zen-Tracy.lib を whole-archive する。
                conf.AdditionalLinkerOptions.Add("/WHOLEARCHIVE:Zen-Tracy");
            }

            // PIX(USE_PIX + WinPixEventRuntime.lib)は全 win64 モジュールへ CommonProject.ConfigureWin64 が
            // 一元供給する(CPU PIX マーカーは各モジュールで実体化し import lib を直接リンクする必要があるため)。
        }
    }
}
