using Sharpmake;

namespace Zen
{
    // OpenEXR(例外を使う)を隔離する静的ライブラリ。エンジン既定は _HAS_EXCEPTIONS=0 /EHs- のため、
    // 例外を有効化した本モジュールの境界関数(catch(...) で吸収)だけを Image モジュールへ公開する。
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

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            // OpenEXR は C++ 例外を使う: エンジン既定(_HAS_EXCEPTIONS=0)を外し /EHsc を有効化する。
            conf.Defines.Remove("_HAS_EXCEPTIONS=0");
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Exceptions.Enable);
        }
    }
}
