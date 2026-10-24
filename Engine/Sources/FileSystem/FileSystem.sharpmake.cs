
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

        // Debug=DLL / 非Debug=モノリシックLib(出力種別は CommonProject が決める)。
        protected override string ModuleApiName => "FILESYSTEM";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);
        }
    }
}
