namespace Zen
{
    [Sharpmake.Generate]
    public class NetTestsProject : CommonProject
    {
        public NetTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "NetTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<NetProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
