using Sharpmake;
using System.IO;

namespace Zen
{
    // meshoptimizer(ZenThirdparty で生成したプレビルド)。
    //   - lib/win64/debug/meshoptimizer.lib   … /MDd(DLL のデバッグCRT)。Engine の Debug 構成が消費する。
    //   - lib/win64/release/meshoptimizer.lib … /MD (DLL のリリースCRT)。Engine の Profile/Retail/Asan が共用する。
    // ソースはビルドしない。利用側は conf.AddPublicDependency<MeshoptimizerProject>(target) で参照する。
    [Sharpmake.Export]
    public class MeshoptimizerProject : CommonProject
    {
        public static readonly string MeshoptimizerRootPath = @"[project.SharpmakeCsPath]";

        public MeshoptimizerProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "meshoptimizer";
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

            conf.IncludeSystemPaths.Add(Path.Combine(MeshoptimizerRootPath, "include"));

            // Engine の Debug のみデバッグCRT(/MDd)。それ以外(Profile/Retail/Asan)は /MD の release を共用。
            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(MeshoptimizerRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("meshoptimizer.lib");
        }
    }
}
