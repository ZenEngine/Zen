using Sharpmake;
using System.IO;

namespace Zen
{
    // FreeType 2.14.3 プレビルド(ZenThirdparty で生成)。Debug=/MTd, Release=/MT の 2 バリアント。
    // ライセンス: FTL(FreeType License)側を選択(GPLv2 とのデュアル)。
    // 構成は上流既定(内蔵 gzip・png/HarfBuzz 連携無し)なので追加のリンク依存は無い。
    [Sharpmake.Export]
    public class FreetypeProject : CommonProject
    {
        public static readonly string FreetypeRootPath = @"[project.SharpmakeCsPath]";

        public FreetypeProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "freetype";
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

            conf.IncludeSystemPaths.Add(Path.Combine(FreetypeRootPath, "include"));

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(FreetypeRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("freetype.lib");
        }
    }
}
