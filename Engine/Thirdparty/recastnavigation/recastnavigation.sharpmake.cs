using Sharpmake;
using System.IO;

namespace Zen
{
    // recastnavigation 1.6.0 プレビルト(ZenThirdparty の Sharpmake フローで生成)。Recast / Detour / DetourCrowd /
    // DetourTileCache / DebugUtils を 1 本の静的ライブラリにまとめている。
    //   - lib/win64/debug/recastnavigation.lib   … /MDd(DLL のデバッグCRT)。Engine の Debug 構成が消費する。
    //   - lib/win64/release/recastnavigation.lib … /MD (DLL のリリースCRT)。Engine の Profile/Retail/Asan が共用する。
    // 公開ヘッダは include/ に平置き(#include <Recast.h> / <DetourNavMesh.h> / <DetourCrowd.h> …)。
    // ソースはビルドしない。利用側は conf.AddPrivateDependency<RecastNavigationProject>(target) で参照し、
    // Recast/Detour の型は自モジュールの Private に閉じ込める(Jolt と同じ流儀)。
    [Sharpmake.Export]
    public class RecastNavigationProject : CommonProject
    {
        public static readonly string RecastRootPath = @"[project.SharpmakeCsPath]";

        public RecastNavigationProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "recastnavigation";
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

            conf.IncludeSystemPaths.Add(Path.Combine(RecastRootPath, "include"));

            // Engine の Debug のみデバッグCRT(/MDd)。それ以外(Profile/Retail/Asan)は /MD の release を共用。
            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(RecastRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("recastnavigation.lib");
        }
    }
}
