using Sharpmake;
using System.IO;

namespace Zen
{
    // GoogleTest + GoogleMock プレビルド(ZenThirdparty で生成)。Debug=/MTd, Release=/MT。
    // gtest/ と gmock/ の公開ヘッダは include\ 配下に統合済み。利用側は <gtest/gtest.h> / <gmock/gmock.h>。
    // 注意: これは Engine の既存ソース統合(GoogleTest をソースからビルド)を「差し替える」エクスポート。
    [Sharpmake.Export]
    public class GoogleTestProject : CommonProject
    {
        public static readonly string GoogleTestRootPath = @"[project.SharpmakeCsPath]";

        public GoogleTestProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "GoogleTest";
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

            conf.IncludeSystemPaths.Add(Path.Combine(GoogleTestRootPath, "include"));

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(GoogleTestRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("GoogleTest.lib");
        }
    }
}
