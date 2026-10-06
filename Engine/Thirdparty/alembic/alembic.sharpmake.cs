using Sharpmake;
using System.IO;

namespace Zen
{
    // Alembic 1.8 プレビルト(ZenThirdparty の CMake フローで生成した静的ライブラリ、Ogawa バックエンドのみ)。
    //   - lib/win64/debug/Alembic.lib   … /MTd。Engine の Debug 構成が消費する。
    //   - lib/win64/release/Alembic.lib … /MT。Engine の Profile/Retail/Asan が共用する。
    // Imath に依存する(AddPublicDependency で連鎖リンクされる)。
    // ヘッダは include/Alembic/ 配下(#include <Alembic/AbcGeom/All.h>)。
    // 注意: Alembic は API が例外を投げる。利用側モジュールは _HAS_EXCEPTIONS=0 を外し /EHsc を有効にすること。
    [Sharpmake.Export]
    public class AlembicProject : CommonProject
    {
        public static readonly string AlembicRootPath = @"[project.SharpmakeCsPath]";

        public AlembicProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "alembic";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";

            conf.AddPublicDependency<ImathProject>(target);
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            conf.IncludeSystemPaths.Add(Path.Combine(AlembicRootPath, "include"));

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(AlembicRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("Alembic.lib");
        }
    }
}
