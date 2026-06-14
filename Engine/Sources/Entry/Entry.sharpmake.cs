
using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class EntryProject : CommonProject
    {
        public EntryProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Entry";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Exe;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPrivateDependency<AppCoreProject>(target);
            conf.AddPrivateDependency<EngineProject>(target);
            conf.AddPrivateDependency<UiProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);

            // Debugのみ Tracyクライアント(.lib)をリンクする([[cpu-profiling]])。
            // 計装側(Ui等)が参照する tracy::* シンボルは、ここでリンクされる TracyClient で解決される。
            if (target.Optimization == Optimization.Debug)
            {
                conf.AddPrivateDependency<TracyProject>(target);
            }
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);
            conf.Options.Add(Options.Vc.Linker.SubSystem.Windows);

            // 静的自己登録(CVar/ConsoleCommand/TypeRegistry)を保持するためファーストパーティをwhole-archive。
            AddFirstPartyWholeArchive(conf, "Core", "AppCore", "Engine", "Ui", "FileSystem", "Rhi", "RenderCore");
        }
    }
}