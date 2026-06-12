
namespace Zen
{
    [Sharpmake.Generate]
    public class FileSystemProject : CommonProject
    {
        public FileSystemProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "FileSystem";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);
        }
    }
}
