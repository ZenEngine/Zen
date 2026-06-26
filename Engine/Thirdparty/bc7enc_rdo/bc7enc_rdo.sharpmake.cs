using Sharpmake;
using System.IO;

namespace Zen
{
    [Sharpmake.Export]
    public class Bc7EncRdoProject : CommonProject
    {
        public static readonly string Bc7EncRdoRootPath = @"[project.SharpmakeCsPath]";

        public Bc7EncRdoProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "bc7enc_rdo";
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

            conf.IncludeSystemPaths.Add(Path.Combine(Bc7EncRdoRootPath, "Include"));
            conf.LibraryPaths.Add(Path.Combine(Bc7EncRdoRootPath, "Lib", "Windows"));
            conf.LibraryFiles.Add("bc7enc.lib");
        }
    }
}
