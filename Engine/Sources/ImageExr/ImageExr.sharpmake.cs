using Sharpmake;

namespace Zen
{
    // OpenEXR(例外を使う)を隔離する静的ライブラリ。エンジンはエラー処理に例外を使わないため、
    // 本モジュールの境界関数(catch(...) で吸収)だけを Image モジュールへ公開する。
    // 例外はこのライブラリの外へ伝播しない契約(公開 API は bool 戻り)。
    [Sharpmake.Generate]
    public class ImageExrProject : CommonProject
    {
        public ImageExrProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "ImageExr";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib; // 常に静的 lib(例外設定を DLL 境界に出さない)

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPrivateDependency<CoreProject>(target); // ModuleBoilerplate(静的リンクアンカー)
            conf.AddPrivateDependency<OpenEXRProject>(target);
        }
    }
}
