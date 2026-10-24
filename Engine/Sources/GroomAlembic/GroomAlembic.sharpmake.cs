using Sharpmake;

namespace Zen
{
    // Alembic(例外を使う)を隔離する静的ライブラリ: .abc の曲線(ICurves)をグルームのソース(GroomSource)へ読む
    // (Docs/Design/StrandHair.md §2.3)。エンジン既定は _HAS_EXCEPTIONS=0 /EHs- のため、例外を有効化した本モジュールの
    // 境界関数(catch で吸収し、結果の ok / error で返す)だけを公開する。例外はこのライブラリの外へ伝播しない契約。
    [Sharpmake.Generate]
    public class GroomAlembicProject : CommonProject
    {
        public GroomAlembicProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "GroomAlembic";
        }

        // 役割(Docs/Design/Plugins.md §4)。
        public override ModuleRole Role => ModuleRole.Cook;

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib; // 常に静的 lib(例外設定を DLL 境界に出さない)

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);       // String / Vector3f
            conf.AddPublicDependency<GroomCookProject>(target);  // GroomSource(読んだ結果の形)
            conf.AddPrivateDependency<AlembicProject>(target);
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            // Alembic は C++ 例外を使う: エンジン既定(_HAS_EXCEPTIONS=0)を外し /EHsc を有効化する。
            conf.Defines.Remove("_HAS_EXCEPTIONS=0");
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Exceptions.Enable);
        }
    }
}
