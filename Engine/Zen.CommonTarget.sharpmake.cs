
using Sharpmake;
using System;
using System.Collections.Generic;
using System.Diagnostics;

namespace Zen
{
    public static class BuildFeatureFlags
    {
        // Linux クロスコンパイルは sysroot/依存ライブラリの固定方針が決まるまで無効。
        // 有効化するときは ZenDeps.json に LinuxSysroot を復帰し、この値を true にする。
        public static readonly bool EnableLinuxCrossCompile = false;
    }

    [Fragment, Flags]
    public enum Optimization
    {
        Debug = 1 << 0,
        Profile = 1 << 2,
        Retail = 1 << 3,
        // AddressSanitizer 専用構成。モノリシック(Lib)・最適化あり(Profile相当)+デバッグ情報+asserts+ASan。
        // 普段使いではなく、テストをメモリエラー検出付きで回すための独立構成(Debug とは別物)。
        Asan = 1 << 4
    }

    [Fragment, Flags]
    public enum GraphicAPI
    {
        DirectX12 = 0x01,
        Vulkan    = 0x02,
        Metal     = 0x04,
        // GPU を持たないダミーRHI(NullRHI)。ヘッドレス(Linux クロス/CI)で build+link+起動を成立させる。
        Null      = 0x08
    }

    [Fragment, Flags]
    public enum MemoryAllocator
    {
        System = 1 << 0,
        Mimalloc = 1 << 1
    }

    [DebuggerDisplay("\"{Platform}_{DevEnv}\" {Name}")]
    public class CommonTarget : Sharpmake.ITarget
    {
        public Platform Platform;
        public DevEnv DevEnv;
        public Optimization Optimization;
        public Blob Blob;
        public BuildSystem BuildSystem;
        public GraphicAPI GraphicAPI;
        public MemoryAllocator MemoryAllocator;

        public CommonTarget() { }

        public CommonTarget(
            Platform platform,
            DevEnv devEnv,
            Optimization optimization,
            Blob blob,
            BuildSystem buildSystem,
            GraphicAPI graphicAPI,
            MemoryAllocator memoryAllocator
        )
        {
            Platform = platform;
            DevEnv = devEnv;
            Optimization = optimization;
            Blob = blob;
            BuildSystem = buildSystem;
            GraphicAPI = graphicAPI;
            MemoryAllocator = memoryAllocator;
        }

        public override string Name
        {
            get
            {
                var nameParts = new List<string>
                {
                    Optimization.ToString()
                };
                return string.Join(" ", nameParts);
            }
        }

        public string SolutionPlatformName
        {
            get
            {
                var nameParts = new List<string>();

                nameParts.Add(Platform.ToString());

                return string.Join("_", nameParts);
            }
        }

        /// <summary>
        /// returns a string usable as a directory name, to use for instance for the intermediate path
        /// </summary>
        public string DirectoryName
        {
            get
            {
                var dirNameParts = new List<string>();

                dirNameParts.Add(Platform.ToString());
                dirNameParts.Add(Optimization.ToString());
                dirNameParts.Add(BuildSystem.ToString());

                return string.Join("_", dirNameParts);
            }
        }

        public override Sharpmake.Optimization GetOptimization()
        {
            switch (Optimization)
            {
                case Optimization.Debug:
                    return Sharpmake.Optimization.Debug;
                // Asan は最適化あり(Profile/Retail と同じ Release 側)。モノリシック Lib 群に属する。
                case Optimization.Asan:
                case Optimization.Profile:
                case Optimization.Retail:
                    return Sharpmake.Optimization.Release;
                default:
                    throw new NotSupportedException("Optimization value " + Optimization.ToString());
            }
        }

        public override Platform GetPlatform()
        {
            return Platform;
        }

        public static CommonTarget[] GetDefaultTargets()
        {
            var result = new List<CommonTarget>();
            result.AddRange(GetWin64Targets());
            // Linux クロス(ヘッドレス/NullRHI)は `/linux` 指定時のみ追加する。
            // 既定(未指定)では Windows 生成は一切変わらない。
            if (BuildFeatureFlags.EnableLinuxCrossCompile && Main.Arguments.EnableLinux)
            {
                result.AddRange(GetLinuxTargets());
            }
            return result.ToArray();
        }

        // Windows→Linux クロスコンパイル用ターゲット(GPU は NullRHI)。VS同梱 clang + lld + sysroot で生成する。
        public static CommonTarget[] GetLinuxTargets()
        {
            var defaultTarget = new CommonTarget(
                Platform.linux,
                DevEnv.make,
                Optimization.Debug | Optimization.Profile | Optimization.Retail,
                Blob.NoBlob,
                BuildSystem.MSBuild,
                GraphicAPI.Null,
                MemoryAllocator.System
            );

            return new[] { defaultTarget };
        }

        // メモリバックエンド(Zen.CommonProject の [Configure(MemoryAllocator.*)] が ZEN_MEMORY_BACKEND_* を定義):
        //   - Debug/Profile/Retail = Mimalloc(Engine/Thirdparty/mimalloc の静的 lib。Core の Memory::Backend だけがリンクする)
        //   - Asan                 = System(mi_malloc 経由の確保は ASan の計装(redzone)を受けないため、検出力を落とさない)
        // 同じ Optimization に両方は生成しない(構成名は Optimization だけで決まるため衝突する)。
        public static CommonTarget[] GetWin64Targets()
        {
            var defaultTarget = new CommonTarget(
                Platform.win64,
                DevEnv.vs2026,
                Optimization.Debug | Optimization.Profile | Optimization.Retail,
                Blob.NoBlob,
                BuildSystem.MSBuild,
                GraphicAPI.DirectX12,
                MemoryAllocator.Mimalloc
            );

            var asanTarget = new CommonTarget(
                Platform.win64,
                DevEnv.vs2026,
                Optimization.Asan,
                Blob.NoBlob,
                BuildSystem.MSBuild,
                GraphicAPI.DirectX12,
                MemoryAllocator.System
            );

            // make a fastbuild version of the target
            //var fastBuildTarget = (CommonTarget)defaultTarget.Clone(
            //    Blob.FastBuildUnitys,
            //    BuildSystem.FastBuild
            //);

            //return new[] { defaultTarget, fastBuildTarget };
            return new[] { defaultTarget, asanTarget };
        }

        public static CommonTarget[] GetWin64HostToolTargets()
        {
            // ホストツール(ZenTools 等)は Debug 構成のみ。ツールは構成非依存なので Debug 一本で十分
            // (BC7 は bc7e prebuilt = Debug:/MTd, Release:/MT でエンジンの静的CRTと一致。旧 bc7enc /MD
            //  による RuntimeLibrary 不一致(LNK2038)は解消済み。将来 Release 構成を足すことも可能)。
            // MemoryAllocator は GetWin64Targets の Debug と一致させる(ツールは Core の Debug 構成に依存するため)。
            var defaultTarget = new CommonTarget(
                Platform.win64,
                DevEnv.vs2026,
                Optimization.Debug,
                Blob.NoBlob,
                BuildSystem.MSBuild,
                GraphicAPI.DirectX12,
                MemoryAllocator.Mimalloc
            );

            return new[] { defaultTarget };
        }

        /// <summary>
        /// エディタ / zen.exe がプロセス内で使う cook・import 用のホストツール(cooker DLL・変換 exe)。
        /// **Debug と Profile の両方**を作り、エディタは既定で Profile を使う(Debug へは Preferences › Runtime › Cook tools configuration / zen.exe の --cook-tools-config で切り替え)。
        /// 理由: Debug の STL イテレータ検査・最適化なしで、並列 cook がプロセス内のロックを取り合って実質直列になっていた
        /// (EditorPerfMeasurement.md §8.1)。出力先は Debug = binaries/tools、Profile = binaries/tools/profile(並べて置く)。
        /// Profile ではエンジンのモジュールが静的 Lib なので、各ホスト DLL は Core 等を内蔵した自己完結の DLL になる。
        /// ビルド時に使うツール(HeaderTool・ShaderBuild・ShaderCompiler)は <see cref="GetWin64HostToolTargets"/>(Debug のみ)のまま。
        /// </summary>
        public static CommonTarget[] GetWin64CookToolTargets()
        {
            CommonTarget debug = GetWin64HostToolTargets()[0];
            var profile = new CommonTarget(
                Platform.win64,
                DevEnv.vs2026,
                Optimization.Profile,
                Blob.NoBlob,
                BuildSystem.MSBuild,
                GraphicAPI.DirectX12,
                MemoryAllocator.Mimalloc
            );
            return new[] { debug, profile };
        }
    }
}
