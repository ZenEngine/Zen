using Sharpmake;
using System.IO;

namespace Zen
{
    // GoogleTest + GoogleMock (v1.15.2)。
    // amalgamationのgtest-all.cc / gmock-all.ccだけをコンパイルする(個別.ccやsamples/testは対象外)。
    [Sharpmake.Generate]
    public class GoogleTestProject : CommonProject
    {
        public static readonly string GoogleTestRootPath = @"[project.SharpmakeCsPath]";

        public GoogleTestProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "GoogleTest";

            // 巨大なリポジトリツリーをglobしないよう、拡張子globを無効化して明示指定する。
            SourceRootPath = @"[project.SharpmakeCsPath]";
            SourceFilesExtensions.Clear();
            SourceFiles.Add(@"[project.SharpmakeCsPath]\googletest\src\gtest-all.cc");
            SourceFiles.Add(@"[project.SharpmakeCsPath]\googlemock\src\gmock-all.cc");
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Thirdparty";
            conf.Output = Configuration.OutputType.Lib;

            // gtest-all.cc は src/gtest.cc を、gmock-all.cc は src/gmock.cc を相対includeするため、
            // 各モジュールのルート(src/の親)を内部includeに加える。
            conf.IncludePrivatePaths.Add(Path.Combine(GoogleTestRootPath, "googletest"));
            conf.IncludePrivatePaths.Add(Path.Combine(GoogleTestRootPath, "googlemock"));

            // 公開ヘッダ。
            conf.IncludePaths.Add(Path.Combine(GoogleTestRootPath, "googletest", "include"));
            conf.IncludePaths.Add(Path.Combine(GoogleTestRootPath, "googlemock", "include"));

            // サードパーティなので警告レベルを下げる。
            conf.Options.Add(Options.Vc.General.WarningLevel.Level3);
        }
    }
}
