namespace Zen
{
    [Sharpmake.Generate]
    public class JsonTestsProject : CommonProject
    {
        public JsonTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "JsonTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<JsonProject>(target);
            // Json が DLL のとき Core/FileSystem は推移リンクされないので、テストが直接使う分を明示依存。
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
