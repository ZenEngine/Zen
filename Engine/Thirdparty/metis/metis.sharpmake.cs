using Sharpmake;
using System.IO;

namespace Zen
{
    // METIS 5.2(KarypisLab/METIS 272d4a9・GKlib 3b7d61b。Apache 2.0。LICENSE-METIS.txt / LICENSE-GKlib.txt)のプレビルド静的 lib。
    // グラフ分割の実験用(MeshletCookQuality.md §100: クラスタ化・グループ化の境界の辺を METIS で最小にする opt-in の印 GCM / GGM / GKM)。
    //   - include/metis.h は IDXTYPEWIDTH / REALTYPEWIDTH = 32 を先頭で定義した版(lib と同じ幅)。
    //   - lib/win64/debug/{metis,GKlib}.lib   … /MDd。Engine の Debug 構成が消費する。
    //   - lib/win64/release/{metis,GKlib}.lib … /MD。Profile/Retail/Asan が共用する。
    // 作り方: CMake(Visual Studio 18 2026・x64)で GKlib を install → METIS は build/xinclude に幅を定義した metis.h を置いて
    // libmetis/metis.vcxproj を MSBuild(cmake --build は .slnx を扱えない)。ソースはビルドしない。
    // 利用側は conf.AddPrivateDependency<MetisProject>(target) で参照し、ZEN_WITH_METIS=1 が付く。
    [Sharpmake.Export]
    public class MetisProject : CommonProject
    {
        public static readonly string MetisRootPath = @"[project.SharpmakeCsPath]";

        public MetisProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "metis";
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

            conf.IncludeSystemPaths.Add(Path.Combine(MetisRootPath, "include"));
            conf.ExportDefines.Add("ZEN_WITH_METIS=1");

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(MetisRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("metis.lib");
            conf.LibraryFiles.Add("GKlib.lib");
        }
    }
}
