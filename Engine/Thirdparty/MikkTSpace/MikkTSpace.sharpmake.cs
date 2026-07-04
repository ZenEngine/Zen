using Sharpmake;
using System.IO;

namespace Zen
{
    // MikkTSpace プレビルト(ZenThirdparty で生成したプレビルド)。
    //   - lib/win64/debug/MikkTSpace.lib   … /MTd。Engine の Debug 構成が消費する。
    //   - lib/win64/release/MikkTSpace.lib … /MT。Engine の Profile/Retail/Asan が共用する。
    // 利用側は conf.AddPublicDependency<MikkTSpaceProject>(target) で参照する。
    [Sharpmake.Export]
    public class MikkTSpaceProject : CommonProject
    {
        public static readonly string MikkTSpaceRootPath = @"[project.SharpmakeCsPath]";

        public MikkTSpaceProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "MikkTSpace";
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

            conf.IncludeSystemPaths.Add(Path.Combine(MikkTSpaceRootPath, "include"));

            // Engine の Debug のみデバッグCRT(/MTd)。それ以外(Profile/Retail/Asan)は /MT の release を共用。
            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(MikkTSpaceRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("MikkTSpace.lib");
        }
    }
}
