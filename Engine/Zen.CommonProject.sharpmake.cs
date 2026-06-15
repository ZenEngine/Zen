using Sharpmake;
using System.Collections.Generic;
using System.IO;

namespace Zen
{
    public static class ConfigurePriorities
    {
        public const int All = -75;
        public const int Platform = -50;
        public const int Optimization = -25;
        /*     SHARPMAKE DEFAULT IS 0     */
        public const int Blobbing = 25;
        public const int BuildSystem = 50;
        public const int Compiler = 75;
    }

    public abstract class CommonProject : Sharpmake.Project
    {
        protected CommonProject()
            : base(typeof(CommonTarget))
        {
            IsFileNameToLower = false;
            IsTargetFileNameToLower = false;
        }

        // ファーストパーティのエンジンモジュールは自分のAPIプレフィックス(例 "CORE" → ZNCORE_API)を返す。
        // 非nullなら: Debugでは DLL(モジュラー)、それ以外は Lib(モノリシック)。UEのmodular/monolithicと同じ。
        // null(既定)= 非モジュール(Exe/テスト/Thirdparty)で、常に既定の出力のまま。
        protected virtual string ModuleApiName => null;

        [ConfigurePriority(ConfigurePriorities.All)]
        [Configure]
        public virtual void ConfigureAll(Configuration conf, CommonTarget target)
        {
            conf.ProjectFileName = "[project.Name]_[target.Platform]";

            conf.ProjectPath = Path.Combine(Globals.IntermediateDirectory, @"ProjectFiles\[project.Name]");
            conf.IntermediatePath = Path.Combine(Globals.IntermediateDirectory, @"Obj\[target.DirectoryName]\[project.Name]");
            conf.TargetFileName = "Zen-[project.Name]";
            conf.TargetPath = Path.Combine(Globals.OutputDirectory, "[target.Platform]", "[target.Optimization]");
            conf.Output = Configuration.OutputType.Lib;

            //conf.Options.Add(Options.Vc.General.TreatWarningsAsErrors.Enable);
            conf.Options.Add(Options.Vc.General.CharacterSet.Unicode);
            conf.Options.Add(Options.Vc.General.WarningLevel.Level4);
            conf.Options.Add(Options.Vc.General.ExternalWarningLevel.Level0);
            conf.Options.Add(Options.Vc.Compiler.ConformanceMode.Enable);

            // DLLエクスポートしたクラスが std::vector / std::unique_ptr 等の非エクスポート型を private メンバに
            // 持つと出る定番警告。privateで ABI に影響しないため抑制する(UEも同様に C4251 を無効化)。
            // C4910: dllexport な明示的テンプレートインスタンス化(TCVar)に出る既知の無害警告。
            conf.Options.Add(new Options.Vc.Compiler.DisableSpecificWarnings("4251", "4910"));


            conf.Options.Add(Options.Vc.Compiler.CppLanguageStandard.CPP20);
            conf.Options.Add(Options.Vc.Compiler.RTTI.Disable);

            conf.Options.Add(Options.Clang.Compiler.CppLanguageStandard.Cpp2a);
            conf.Options.Add(Options.Clang.Compiler.Rtti.Disable);

            conf.Options.Add(Options.XCode.Compiler.CppLanguageStandard.CPP20);
            conf.Options.Add(Options.XCode.Compiler.RTTI.Disable);

            conf.Options.Add(Main.Arguments.DisableUnity ? Options.Vc.Compiler.JumboBuild.Disable : Options.Vc.Compiler.JumboBuild.Enable);

            if (DevEnv.VisualStudio.HasFlag(target.DevEnv))
            {
                conf.AdditionalCompilerOptions.Add("/utf-8");
            }

            // モジュラービルド: エンジンモジュールはDebugでDLL、それ以外はLib(モノリシック)。
            // per-module方式(混在=段階的DLL化に対応):
            //   ZEN_<NAME>_DLL    … そのモジュールがDLLのとき、自分+全依存側に伝播(ExportDefines)。
            //   ZEN_<NAME>_EXPORTS … そのモジュール自身のコンパイルにだけ定義(=dllexport側)。
            // <MODULE>_API ヘッダ: DLL定義あり&&EXPORTSあり→dllexport, DLLのみ→dllimport, 無し→空(モノリシック)。
            if (ModuleApiName != null && target.Optimization == Optimization.Debug)
            {
                conf.Output = Configuration.OutputType.Dll;
                conf.Defines.Add("ZEN_" + ModuleApiName + "_EXPORTS");
                conf.Defines.Add("ZEN_" + ModuleApiName + "_DLL");
                conf.ExportDefines.Add("ZEN_" + ModuleApiName + "_DLL");
            }
        }

        #region Platfoms
        [ConfigurePriority(ConfigurePriorities.Platform)]
        [Configure(Platform.win64)]
        public virtual void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            conf.Defines.Add("_HAS_EXCEPTIONS=0");
            conf.Defines.Add("ZEN_PLATFORM_WINDOWS=1");
            conf.Defines.Add("PLATFORM_HEADER_NAME=Windows");
            conf.Defines.Add("ZEN_SIMD_SSE=1");
            conf.Defines.Add("ZEN_SIMD_SSE42=1");
        }

        [ConfigurePriority(ConfigurePriorities.Platform)]
        [Configure(Platform.mac)]
        public virtual void ConfigureMac(Configuration conf, CommonTarget target)
        {
            conf.Defines.Add("ZEN_PLATFORM_MAC=1");
            conf.Defines.Add("PLATFORM_HEADER_NAME=Mac");
            conf.Defines.Add("ZEN_SIMD_SSE=1");
        }

        [ConfigurePriority(ConfigurePriorities.Platform)]
        [Configure(Platform.linux)]
        public virtual void ConfigureLinux(Configuration conf, CommonTarget target)
        {
            conf.Defines.Add("ZEN_PLATFORM_LIXUX=1");
            conf.Defines.Add("PLATFORM_HEADER_NAME=Linux");
            conf.Defines.Add("ZEN_SIMD_NEON=1");
        }

        [ConfigurePriority(ConfigurePriorities.Platform)]
        [Configure(Platform.android)]
        public virtual void ConfigureAndroid(Configuration conf, CommonTarget target)
        {
            conf.Defines.Add("PLATFORM_HEADER_NAME=Android");
            conf.Defines.Add("ZEN_SIMD_SSE=1");
        }
        #endregion

        [Configure(GraphicAPI.DirectX12)]
        public virtual void ConfigureDirectX12(Configuration conf, CommonTarget target)
        {
            conf.Defines.Add("RHI_BACKEND_NAME=D3D12");
            conf.Defines.Add("ZEN_RHI_D3D12=1");
        }

        [Configure(MemoryAllocator.System)]
        public virtual void ConfigureSystemAllocator(Configuration conf, CommonTarget target)
        {
            conf.Defines.Add("ZEN_MEMORY_BACKEND_SYSTEM=1");
        }

        [Configure(MemoryAllocator.Mimalloc)]
        public virtual void ConfigureMimalloc(Configuration conf, CommonTarget target)
        {
            conf.Defines.Add("ZEN_MEMORY_BACKEND_MIMALLOC=1");
        }

        // UEの生成コードに相当する明示的なモジュール登録へ移行するまでは必要。
        // 静的自己登録(CVar/ConsoleCommand/TypeRegistry)を含むファーストパーティlibだけに適用する。
        protected static void AddFirstPartyWholeArchive(Configuration conf, params string[] projectNames)
        {
            foreach (string name in projectNames)
            {
                conf.AdditionalLinkerOptions.Add("/WHOLEARCHIVE:Zen-" + name);
            }
        }

        #region Optimizations
        [ConfigurePriority(ConfigurePriorities.Optimization)]
        [Configure(Optimization.Debug)]
        public virtual void ConfigureDebug(Configuration conf, CommonTarget target)
        {
            conf.DefaultOption = Options.DefaultTarget.Debug;
            //conf.Options.Add(Options.Vc.General.DebugInformation.ProgramDatabase);
            conf.Defines.Add("ZEN_BUILD_DEBUG=1");

            // CPUプロファイリング(Tracy)をDebugで有効化する([[cpu-profiling]])。
            // 計装マクロ ZEN_PROFILE_* / Tracyのゾーンマクロが有効になり、Tracyクライアント実体も
            // この定義で有効化される(Tracyプロジェクトも CommonProject なのでこの定義を受ける)。
            // include パスを全Debugプロジェクトへ通し、どのTUからでも <tracy/Tracy.hpp> を引けるようにする。
            // クライアント.libのリンクは Entry(exe)が Debug限定で Tracy へ依存して行う。
            conf.Defines.Add("ZEN_PROFILE_ENABLED=1");
            conf.Defines.Add("ZEN_PROFILE_BACKEND_TRACY");
            conf.Defines.Add("TRACY_ENABLE");
            conf.IncludePaths.Add(Path.Combine(Globals.RootDirectory, @"Thirdparty\tracy\public"));
        }


        [ConfigurePriority(ConfigurePriorities.Optimization)]
        [Configure(Optimization.Profile)]
        public virtual void ConfigureProfile(Configuration conf, CommonTarget target)
        {
            conf.DefaultOption = Options.DefaultTarget.Release;
            conf.Defines.Add("ZEN_BUILD_PROFILE=1");
        }

        [ConfigurePriority(ConfigurePriorities.Optimization)]
        [Configure(Optimization.Retail)]
        public virtual void ConfigureRetail(Configuration conf, CommonTarget target)
        {
            conf.DefaultOption = Options.DefaultTarget.Release;
            conf.Defines.Add("ZEN_BUILD_RETAIL=1");
            conf.Options.Add(Options.Vc.Compiler.Optimization.MaximizeSpeed);
            conf.Options.Add(Options.Vc.General.WholeProgramOptimization.LinkTime);
            conf.Options.Add(Options.Vc.Linker.LinkTimeCodeGeneration.UseLinkTimeCodeGeneration);
            conf.Options.Add(Options.Vc.Linker.EnableCOMDATFolding.RemoveRedundantCOMDATs);
            conf.Options.Add(Options.Vc.Linker.Reference.EliminateUnreferencedData);
        }

        #endregion
    }
}
