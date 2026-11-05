using Sharpmake;
using System.IO;

namespace Zen
{
    // xxHash プレビルト(ZenThirdparty で生成したプレビルド)。
    //   - lib/win64/debug/xxHash.lib   … /MDd。Engine の Debug 構成が消費する。
    //   - lib/win64/release/xxHash.lib … /MD。Engine の Profile/Retail/Asan が共用する。
    // 利用側は conf.AddPublicDependency<XxHashProject>(target) で参照し、#include <xxhash.h> を使う。
    [Sharpmake.Export]
    public class XxHashProject : CommonProject
    {
        public static readonly string XxHashRootPath = @"[project.SharpmakeCsPath]";

        public XxHashProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "xxHash";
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

            conf.IncludeSystemPaths.Add(Path.Combine(XxHashRootPath, "include"));

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(XxHashRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("xxHash.lib");
        }
    }
}
