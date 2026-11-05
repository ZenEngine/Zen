using Sharpmake;
using System.IO;

namespace Zen
{
    // OpenEXR 3.4 プレビルト(ZenThirdparty の CMake フローで生成した静的ライブラリ)。
    //   - lib/win64/debug/*.lib   … /MDd。Engine の Debug 構成が消費する。
    //   - lib/win64/release/*.lib … /MD。Engine の Profile/Retail/Asan が共用する。
    // Imath に依存する(AddPublicDependency で連鎖リンクされる)。
    // ヘッダは include/OpenEXR/ 配下。<OpenEXR/ImfRgbaFile.h> と <ImfRgbaFile.h> の両方を許容する。
    // 注意: OpenEXR は例外を使う。Engine は全体で例外を有効にしている(/EHsc)。例外はこのライブラリを包むモジュールの中で捕まえる。
    [Sharpmake.Export]
    public class OpenEXRProject : CommonProject
    {
        public static readonly string OpenEXRRootPath = @"[project.SharpmakeCsPath]";

        public OpenEXRProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "openexr";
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

            conf.IncludeSystemPaths.Add(Path.Combine(OpenEXRRootPath, "include"));
            conf.IncludeSystemPaths.Add(Path.Combine(OpenEXRRootPath, "include", "OpenEXR"));

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(OpenEXRRootPath, "lib", "win64", variant));

            // 依存順: OpenEXR → OpenEXRUtil → OpenEXRCore → IlmThread → Iex(+ 内蔵 libdeflate/OpenJPH)
            conf.LibraryFiles.Add("OpenEXR.lib");
            conf.LibraryFiles.Add("OpenEXRUtil.lib");
            conf.LibraryFiles.Add("OpenEXRCore.lib");
            conf.LibraryFiles.Add("IlmThread.lib");
            conf.LibraryFiles.Add("Iex.lib");
        }
    }
}
