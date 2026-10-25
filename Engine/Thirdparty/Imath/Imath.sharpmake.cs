using Sharpmake;
using System.IO;

namespace Zen
{
    // Imath 3.2.2 プレビルト(ZenThirdparty の CMake フローで生成した静的ライブラリ)。
    //   - lib/win64/debug/Imath.lib   … /MDd。Engine の Debug 構成が消費する。
    //   - lib/win64/release/Imath.lib … /MD。Engine の Profile/Retail/Asan が共用する。
    // ヘッダは include/Imath/ 配下。<Imath/ImathVec.h> と <ImathVec.h> の両方の書き方を許容する。
    // 利用側は conf.AddPublicDependency<ImathProject>(target) で参照する。
    [Sharpmake.Export]
    public class ImathProject : CommonProject
    {
        public static readonly string ImathRootPath = @"[project.SharpmakeCsPath]";

        public ImathProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "Imath";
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

            conf.IncludeSystemPaths.Add(Path.Combine(ImathRootPath, "include"));
            conf.IncludeSystemPaths.Add(Path.Combine(ImathRootPath, "include", "Imath"));

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(ImathRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("Imath.lib");
        }
    }
}
