namespace Zen
{
    [Sharpmake.Generate]
    public class JsonProject : CommonProject
    {
        public JsonProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Json";
        }

        // Debug=DLL / 非Debug=モノリシックLib。
        protected override string ModuleApiName => "JSON";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");
            conf.Defines.Add("_SILENCE_CXX17_ITERATOR_BASE_CLASS_DEPRECATION_WARNING");

            // Core 型(TString 等)を直接 include して使うので明示宣言(UE流の「使う依存は宣言する」)。
            // 無くても FileSystem 経由で推移リンクされるが、直接利用を明示する方が正しい。
            conf.AddPublicDependency<CoreProject>(target);
            conf.AddPublicDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<RapidJsonProject>(target);
        }
    }
}
