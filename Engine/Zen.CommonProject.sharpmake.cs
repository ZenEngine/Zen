using Sharpmake;
using System;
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

            // 構成ごとに出力種別や依存が異なってよい(Debug=モジュラーDLL / Profile/Retail/Asan=モノリシックLib)。
            // 既定(false)だと Sharpmake は「先頭構成」だけで ProjectReference の要否を判断し、先頭が Lib 構成だと
            // DLL 構成に必要なビルド順参照まで丸ごと落とす → 並列リビルドが LNK1181 で壊れる(VS/CI とも)。
            // true にすると「いずれかの構成が参照を要すれば出す」+ 構成間の依存差異チェックを無効化する。
            AllowInconsistentDependencies = true;
        }

        // ファーストパーティのエンジンモジュールは自分のAPIプレフィックス(例 "CORE" → ZNCORE_API)を返す。
        // 非nullなら: Debugでは DLL(モジュラー)、それ以外は Lib(モノリシック)。
        // null(既定)= 非モジュール(Exe/テスト/Thirdparty)で、常に既定の出力のまま。
        protected virtual string ModuleApiName => null;

        protected static string HostToolsTargetPath => Path.Combine(Globals.OutputDirectory, "tools");

        protected static void UseHostToolsTargetPath(Configuration conf)
        {
            conf.TargetPath = HostToolsTargetPath;
        }

        // ホストツール(binaries/tools)へ、その構成のモジュール DLL をリンク相手そのものからコピーする後処理。
        // 古い snapshot が残るとリンク時とロード時で別バージョンを掴む(静かな ABI ずれ)ので毎ビルド同期するが、
        // `copy /Y` だと「中身が同じでもエディタが DLL をロード中なら上書き失敗 = ビルド失敗」になる。
        // robocopy は サイズ+更新時刻が同じファイルを既定でスキップし(コピー先を開かない)、違うときだけ
        // コピーする。ロック中で中身が違う場合は /R:0 で即エラー(終了コード 8 以上)= ABI ずれを黙認しない。
        // robocopy の終了コード 0〜7 は成功(0 = 同一で何もしない、1 = コピーした)なので 0 へ正規化する。
        protected static void AddHostToolsModuleCopies(Configuration conf, CommonTarget target, params string[] modules)
        {
            string moduleBinaries = Path.Combine(
                Globals.OutputDirectory,
                target.Platform.ToString(),
                target.Optimization.ToString().ToLowerInvariant());
            foreach (string module in modules)
            {
                conf.EventPostBuild.Add(
                    $@"robocopy ""{moduleBinaries}"" ""{HostToolsTargetPath}"" ""{module}"" /R:0 /W:0 /NJH /NJS /NDL /NP & if errorlevel 8 (exit /b 1) else (exit /b 0)");
            }
        }

        // 共有 PCH(ZenPCH.h)を有効化する。ZenPCH.h は Core/Public にあり、Core 依存の全モジュールの
        // include パス上にあるため <ZenPCH.h> で解決できる。呼び出すモジュールは /Yc 生成用の
        // Private/ZenPCH.cpp(include 1 行)を持つこと(.pch はモジュール×構成ごとに個別生成)。
        // ZenPCH.h は Core 全 TU に force-include されるのと同様、有効化した各モジュールの全 TU に効く。
        protected static void EnableSharedPch(Configuration conf)
        {
            conf.PrecompHeader = "ZenPCH.h";
            conf.PrecompSource = "Private/ZenPCH.cpp";
            // ZenPCH.h を全 TU に force-include(/FI)する。unity 有効時は Sharpmake が生成する blob が
            // 既に include するので冗長(pragma once で無害)だが、unity 無効(例: CoreTests は JumboBuild.Disable)
            // だと実 .cpp が ZenPCH.h を include せず /Yu が C1010 で失敗するため force-include が必須。
            conf.ForcedIncludes.Add("ZenPCH.h");
        }

        // グラフィクスモジュール用の共有 PCH(ZenRhiPCH.h = ZenPCH + Rhi ファサード)。
        // Rhi.h は d3d12.h/dxgi 経由で COM/RPC 連鎖(rpc.h)を引き 1 TU あたり約 0.27s かかるため、
        // Rhi.h を引く TU が多いモジュール(Renderer 等)ではこれを PCH に畳むと大きく効く。
        // ZenRhiPCH.h は Rhi/Public にあり、Rhi に(推移的にでも)依存するモジュールの include パス上
        // でしか解決できない。RHI を使わないモジュールに使うと無関係な d3d12 を PCH に持ち込むので
        // 使わないこと(そもそも include が解決しない)。
        protected static void EnableSharedRhiPch(Configuration conf)
        {
            conf.PrecompHeader = "ZenRhiPCH.h";
            conf.PrecompSource = "Private/ZenPCH.cpp";
            conf.ForcedIncludes.Add("ZenRhiPCH.h");
        }

        // テストモジュール用の共有 PCH(ZenTestPCH.h = ZenPCH + gtest)。gtest は 26k 行規模の
        // テンプレートヘッダで、テストモジュールは unity 無効のため各テスト .cpp が個別展開すると重い。
        // gtest を多く使うテストモジュール(目安: gtest を include する .cpp が 5 本以上)に適用する。
        // ZenTestPCH.h は Testing モジュール(Export・ヘッダのみ)にあるので、呼び出す側は
        // AddPrivateDependency<TestingProject> を張ること(gtest 本体の依存は別途必要)。
        protected static void EnableSharedTestPch(Configuration conf)
        {
            conf.PrecompHeader = "ZenTestPCH.h";
            conf.PrecompSource = "Private/ZenPCH.cpp";
            conf.ForcedIncludes.Add("ZenTestPCH.h");
        }

        // ZenShaderCompiler 生成の .g.h(C++ ミラー構造体 + レイアウト static_assert)を使うプロジェクト用。
        // include パスを通し、シェーダービルド(ShaderAssets)が先に走るようビルド順依存を張る。
        // 依存は OnlyBuildOrder(リンクなし。ShaderAssets は NMake でスタンプのみ出力)。
        protected static void AddGeneratedShaderHeaders(Configuration conf, CommonTarget target)
        {
            conf.IncludePaths.Add(Path.Combine(Globals.IntermediateDirectory, @"Generated\Shaders\include\targets\windows-dx12"));
            conf.AddPrivateDependency<ShaderAssetsProject>(target, DependencySetting.OnlyBuildOrder);
        }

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

            conf.Options.Add(Options.Vc.General.TreatWarningsAsErrors.Enable);
            conf.Options.Add(Options.Vc.General.CharacterSet.Unicode);
            conf.Options.Add(Options.Vc.General.WarningLevel.Level4);
            conf.Options.Add(Options.Vc.General.ExternalWarningLevel.Level0);
            conf.Options.Add(Options.Vc.Compiler.ConformanceMode.Enable);

            // DLLエクスポートしたクラスが std::vector / std::unique_ptr 等の非エクスポート型を private メンバに
            // 持つと出る定番警告。privateで ABI に影響しないため抑制する(C4251 を無効化)。
            // C4910: dllexport な明示的テンプレートインスタンス化(TCVar)に出る既知の無害警告。
            conf.Options.Add(new Options.Vc.Compiler.DisableSpecificWarnings("4251", "4910"));


            conf.Options.Add(Options.Vc.Compiler.CppLanguageStandard.CPP20);
            conf.Options.Add(Options.Vc.Compiler.RTTI.Disable);

            conf.Options.Add(Options.Clang.Compiler.CppLanguageStandard.Cpp2a);
            conf.Options.Add(Options.Clang.Compiler.Rtti.Disable);

            conf.Options.Add(Options.XCode.Compiler.CppLanguageStandard.CPP20);
            conf.Options.Add(Options.XCode.Compiler.RTTI.Disable);

            conf.Options.Add(Main.Arguments.DisableUnity ? Options.Vc.Compiler.JumboBuild.Disable : Options.Vc.Compiler.JumboBuild.Enable);

            // .map はリンカが全シンボルを列挙して書き出す解析用成果物(クラッシュのシンボル化・サイズ分析)で、
            // 通常のビルド/デバッグには不要。既定(Normal)だと毎リンク生成されリンク時間を食うため無効化する。
            // 必要時はこの行を Full に変えて再生成するか、対象プロジェクトだけ個別に有効化する。
            conf.Options.Add(Options.Vc.Linker.GenerateMapFile.Disable);

            if (DevEnv.VisualStudio.HasFlag(target.DevEnv))
            {
                conf.AdditionalCompilerOptions.Add("/utf-8");
            }

            // プラットフォーム固有フォルダ(Private/Windows・Linux・Mac 等)は、ターゲットのプラットフォームに
            // 一致するものだけをビルドする。これらの .cpp は対応OSのヘッダ(Windows.h 等)を無条件 include する
            // ため、#if ガードだけでは別プラットフォームのコンパイルを通せない。フォルダ単位で除外する。
            if (target.Platform != Platform.win64)
            {
                conf.SourceFilesBuildExcludeRegex.Add(@"[\\/]Windows[\\/]");
            }
            if (target.Platform != Platform.linux)
            {
                conf.SourceFilesBuildExcludeRegex.Add(@"[\\/]Linux[\\/]");
            }
            if (target.Platform != Platform.mac)
            {
                conf.SourceFilesBuildExcludeRegex.Add(@"[\\/]Mac[\\/]");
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

            // PIX(USE_PIX + WinPixEventRuntime.lib)を全 win64 モジュールへ一元供給する。
            // PIX の CPU マーカー(PIXBeginEvent 等)は include した各モジュールで実体化されるため、その
            // import lib を各モジュールが直接リンクする必要がある(Export lib は DLL 境界を越えて推移伝播しない
            // ので、Core→Pix 公開だけでは中間 DLL に届かない)。PixProject 自身は自己依存になるため除外。
            // 非Retail のみ USE_PIX/lib を出すのは PixProject 側の分岐に従う。
            if (!(this is PixProject))
            {
                conf.AddPublicDependency<PixProject>(target);
            }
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
            conf.Defines.Add("ZEN_PLATFORM_LINUX=1");
            conf.Defines.Add("PLATFORM_HEADER_NAME=Linux");
            // x86_64 Linux は SSE。NEON は ARM 用なので定義しない([[Color.h]] の SIMD 実装が SSE/NEON で分岐)。
            conf.Defines.Add("ZEN_SIMD_SSE=1");
            conf.Defines.Add("ZEN_SIMD_SSE42=1");

            // Windows ホストから VS同梱 clang + lld で x86_64-linux-gnu をクロスビルドする。
            // sysroot は ZenDependencies が Engine/Thirdparty/LinuxSysroot へ展開したもの(= LINUX_MULTIARCH_ROOT 相当)。
            // 例外は無効(エンジンは _HAS_EXCEPTIONS=0 と対)、RTTI は ConfigureAll の Clang オプションで無効化済み。
            string sysroot = Path.Combine(Globals.RootDirectory, @"Engine\Thirdparty\LinuxSysroot");
            string[] crossFlags =
            {
                "--target=x86_64-unknown-linux-gnu",
                "--sysroot=\"" + sysroot + "\"",
                "-fuse-ld=lld",
                "-msse4.2",
            };
            foreach (string flag in crossFlags)
            {
                conf.AdditionalCompilerOptions.Add(flag);
                conf.AdditionalLinkerOptions.Add(flag);
            }
            conf.AdditionalCompilerOptions.Add("-fno-exceptions");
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

        // GPU を持たないダミーRHI。バックエンド選択マクロのみ定義する(D3D12 専用ライブラリ等は足さない)。
        [Configure(GraphicAPI.Null)]
        public virtual void ConfigureNull(Configuration conf, CommonTarget target)
        {
            conf.Defines.Add("RHI_BACKEND_NAME=Null");
            conf.Defines.Add("ZEN_RHI_NULL=1");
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

        /**
         * <summary>
         * リンク解決後: UE の UELinkerFixups 相当。バイナリ(EXE/DLL)のリンク行に載る**ファーストパーティ
         * static lib** ごとに /INCLUDE:ZenModuleAnchor_&lt;Name&gt; を発行し、各モジュールの
         * ZEN_MODULE_BOILERPLATE(自己登録 TU のアンカー。ZnCore/Modules/ModuleBoilerplate.h)を
         * リンカに強制解決させる。これで静的自己登録(ZEN_IMPLEMENT_MODULE の registrar /
         * リフレクション TypeRegistrar / コマンドレット)の TU がモノリシック構成で無言消失しない。
         * アンカーを持たないモジュールを足すと LNK2001(ZenModuleAnchor_&lt;Name&gt; 未解決)で即座に露見する。
         * whole-archive と違い、モジュラー(Debug)で中間 DLL に消費された static lib(MeshCook 等)は
         * その DLL のリンクでアンカーされ(EXE 側では対象外)、二重取り込みも起きない。
         * </summary>
         */
        public override void PostLink()
        {
            base.PostLink();
            foreach (Configuration conf in Configurations)
            {
                if (conf.Output != Configuration.OutputType.Exe && conf.Output != Configuration.OutputType.Dll)
                {
                    continue;
                }
                // このバイナリのリンク行に実際に載る lib 名。モジュラー(Debug)では中間 DLL に消費された
                // static lib は EXE 側に載らない(その DLL 自身のリンクでアンカーされる)。
                var linkedLibs = new HashSet<string>(conf.DependenciesBuiltTargetsLibraryFiles, StringComparer.OrdinalIgnoreCase);
                var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                foreach (Configuration dependency in conf.ResolvedDependencies)
                {
                    // 対象=自作モジュール(Sources 配下の CommonProject 派生)のみ。Thirdparty(Tracy/GoogleTest/
                    // ImGui 等)はアンカーを持たない。[Export] 系(Slang/NetHost)は Output=None で自然に外れる。
                    if (dependency.Output == Configuration.OutputType.Lib
                        && dependency.Project is CommonProject
                        && dependency.Project.SharpmakeCsPath.IndexOf("Thirdparty", StringComparison.OrdinalIgnoreCase) < 0
                        && linkedLibs.Contains("Zen-" + dependency.Project.Name + ".lib")
                        && seen.Add(dependency.Project.Name))
                    {
                        conf.AdditionalLinkerOptions.Add("/INCLUDE:ZenModuleAnchor_" + dependency.Project.Name);
                    }
                }
            }
        }

        #region Optimizations

        // ▼▼ CPU プロファイラのバックエンド切替(Debug)。ここを書き換えて GenerateProjectFiles.bat を再実行する。▼▼
        //   false = Tracy(既定・クロスプラットフォーム) / true = PIX(Windows。CPU+GPU を PIX Timing Capture で見る)
        private static readonly bool UseProfilerPix = false;

        [ConfigurePriority(ConfigurePriorities.Optimization)]
        [Configure(Optimization.Debug)]
        public virtual void ConfigureDebug(Configuration conf, CommonTarget target)
        {
            conf.DefaultOption = Options.DefaultTarget.Debug;
            //conf.Options.Add(Options.Vc.General.DebugInformation.ProgramDatabase);
            conf.Defines.Add("ZEN_BUILD_DEBUG=1");

            // CPUプロファイリングをDebugで有効化する([[cpu-profiling]])。計装マクロ ZEN_PROFILE_* が有効になる。
            // バックエンドは下の UseProfilerPix 定数で切替(生成時に決定):
            //   - false(既定)= Tracy: クロスプラットフォーム。<tracy/Tracy.hpp> を全Debug TU へ通す。クライアント.libは Entry がリンク。
            //   - true         = PIX  : Windows のみ。CPU 区間を PIXBeginEvent で出し、PIX Timing Capture に CPU+GPU が揃う。
            //                           USE_PIX / WinPixEventRuntime は Core→Pix 公開で Windows 非Retail に供給済み。
            //                           GPU も PIX で見るには --attachPIX(GPUキャプチャ)/ timing.capture(タイミングキャプチャ)を使う。
            // 切替: この定数を書き換えて GenerateProjectFiles.bat を再実行する。
            conf.Defines.Add("ZEN_PROFILE_ENABLED=1");

            if (UseProfilerPix)
            {
                conf.Defines.Add("ZEN_PROFILE_BACKEND_PIX");
            }
            else
            {
                conf.Defines.Add("ZEN_PROFILE_BACKEND_TRACY");
                conf.Defines.Add("TRACY_ENABLE");
                conf.IncludePaths.Add(Path.Combine(Globals.RootDirectory, @"Thirdparty\tracy\public"));
            }
        }

        [ConfigurePriority(ConfigurePriorities.Optimization)]
        [Configure(Optimization.Asan)]
        public virtual void ConfigureAsan(Configuration conf, CommonTarget target)
        {
            // AddressSanitizer 専用の独立構成(Debug とは別物)。
            // モノリシック(Lib): MSVCのASanは単一モジュール+静的ランタイムが最も安定で、Profile/Retailと同じ
            // 非DLL方式を再利用する(ConfigureAllのDLL条件はDebugのみ)。Tracyは有効化しない。
            // 最適化は Profile 相当(/O2)+デバッグ情報(ASanレポートのシンボル化用)。慣例どおり ASan は
            // -O0 ではなく最適化ありで回す(計測が現実的で、スタックトレースも十分得られる)。asserts は有効。
            conf.DefaultOption = Options.DefaultTarget.Release;
            conf.Defines.Add("ZEN_BUILD_ASAN=1");

            conf.AdditionalCompilerOptions.Add("/fsanitize=address");
            // ASan は Edit&Continue・インクリメンタルリンクと非互換。PDB形式のデバッグ情報を使い、増分リンクを切る。
            conf.Options.Add(Options.Vc.General.DebugInformation.ProgramDatabase);
            conf.Options.Add(Options.Vc.Linker.Incremental.Disable);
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
