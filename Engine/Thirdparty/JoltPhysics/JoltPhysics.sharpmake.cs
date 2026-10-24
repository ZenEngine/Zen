using Sharpmake;
using System.IO;

namespace Zen
{
    // Jolt Physics プレビルト(ZenThirdparty の CMake フローで生成した静的ライブラリ)。
    //   - lib/win64/debug/Jolt.lib   … /MTd、CMake Debug 構成 + アサート/デバッグレンダラー有効。
    //   - lib/win64/release/Jolt.lib … /MT、CMake Distribution 構成(プロファイラ/デバッグレンダラー無し)。
    //
    // 重要: Jolt はライブラリと利用側で JPH_* define が一致していないと ODR 違反で壊れる。
    // ここの ExportDefines は ZenThirdparty/Tools/BuildThirdparty.ps1 の CMake オプションと対。
    // どちらかを変えたら必ず両方を更新し、ライブラリを再ビルドすること。
    //   - SIMD は Engine 基準の SSE4.2 まで(AVX/AVX2/LZCNT/TZCNT/F16C/FMADD 無効)。
    //   - FLOATING_POINT_EXCEPTIONS / PROFILER は無効。ObjectStream は有効。
    // 利用側は conf.AddPublicDependency<JoltPhysicsProject>(target) で参照し、#include <Jolt/Jolt.h> を使う。
    [Sharpmake.Export]
    public class JoltPhysicsProject : CommonProject
    {
        public static readonly string JoltRootPath = @"[project.SharpmakeCsPath]";

        public JoltPhysicsProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "JoltPhysics";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";

            // ライブラリのビルド時 define と一致させる(全バリアント共通分)。
            conf.ExportDefines.Add("JPH_OBJECT_STREAM");
            conf.ExportDefines.Add("JPH_OBJECT_LAYER_BITS=16");

            if (target.Optimization == Optimization.Debug)
            {
                // debug バリアント(CMake Debug + USE_ASSERTS=ON + DEBUG_RENDERER_IN_DEBUG_AND_RELEASE=ON)と対。
                conf.ExportDefines.Add("JPH_ENABLE_ASSERTS");
                conf.ExportDefines.Add("JPH_DEBUG_RENDERER");
            }
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            // win64 の SIMD 基準(ライブラリは USE_SSE4_1/USE_SSE4_2 のみ有効でビルド)。
            conf.ExportDefines.Add("JPH_USE_SSE4_1");
            conf.ExportDefines.Add("JPH_USE_SSE4_2");

            conf.IncludeSystemPaths.Add(Path.Combine(JoltRootPath, "include"));

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(JoltRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("Jolt.lib");
        }
    }
}
