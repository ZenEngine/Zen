using Sharpmake;
using System.IO;

namespace Zen
{
    // zlib 1.3.2 プレビュー(ZenThirdparty で生成したプレビルド)。
    //   - lib/win64/debug/zlib.lib   … /MDd(DLL のデバッグCRT)。Engine の Debug 構成が消費する。
    //   - lib/win64/release/zlib.lib … /MD (DLL のリリースCRT)。Engine の Profile/Retail/Asan が共用する。
    // ソースはビルドしない。利用側は conf.AddPublicDependency<ZlibProject>(target) で参照する。
    [Sharpmake.Export]
    public class ZlibProject : CommonProject
    {
        public static readonly string ZlibRootPath = @"[project.SharpmakeCsPath]";

        public ZlibProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "zlib";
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

            conf.IncludeSystemPaths.Add(Path.Combine(ZlibRootPath, "include"));

            // Engine の Debug のみデバッグCRT(/MDd)。それ以外(Profile/Retail/Asan)は /MD の release を共用。
            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(ZlibRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("zlib.lib");
        }
    }
}
