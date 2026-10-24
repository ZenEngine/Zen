using Sharpmake;
using System.IO;

namespace Zen
{
    // HarfBuzz 14.3.1 プレビルド(ZenThirdparty で生成)。Debug=/MTd, Release=/MT の 2 バリアント。
    // ライセンス: MIT(Old MIT)。
    // hb-ft(FreeType 連携)を有効にしてビルドしているため、最終リンクで freetype も必要。
    // AddPublicDependency<FreetypeProject> で利用側へ伝播する。
    [Sharpmake.Export]
    public class HarfbuzzProject : CommonProject
    {
        public static readonly string HarfbuzzRootPath = @"[project.SharpmakeCsPath]";

        public HarfbuzzProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "harfbuzz";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";

            conf.AddPublicDependency<FreetypeProject>(target);
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            conf.IncludeSystemPaths.Add(Path.Combine(HarfbuzzRootPath, "include"));

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(HarfbuzzRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("harfbuzz.lib");
        }
    }
}
