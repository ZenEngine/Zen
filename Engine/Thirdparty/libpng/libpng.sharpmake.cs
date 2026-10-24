using Sharpmake;
using System.IO;

namespace Zen
{
    // libpng 1.6.58 プレビルド(ZenThirdparty で生成)。Debug=/MTd, Release=/MT の 2 バリアント。
    // libpng は zlib を呼ぶため、最終リンクで zlib も必要。AddPublicDependency<ZlibProject> で
    // 利用側へ zlib のリンク要求を伝播する(zlib も Engine\Thirdparty\zlib にプレビルド配置済みであること)。
    [Sharpmake.Export]
    public class LibpngProject : CommonProject
    {
        public static readonly string LibpngRootPath = @"[project.SharpmakeCsPath]";

        public LibpngProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "libpng";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";

            // libpng の最終リンクには zlib が要る。利用側へ伝播する。
            conf.AddPublicDependency<ZlibProject>(target);
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            conf.IncludeSystemPaths.Add(Path.Combine(LibpngRootPath, "include"));

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(LibpngRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("libpng.lib");
        }
    }
}
